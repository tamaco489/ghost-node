#include "ghost/sim/injection.hpp"

#include <algorithm>
#include <stdexcept>
#include <utility>

namespace ghost::sim {
namespace {

using std::chrono::milliseconds;

// NaN はどの比較も false になるので、範囲の中にあることを確かめる形で書く
bool is_rate(double value) { return value >= 0.0 && value <= 1.0; }

bool is_within(milliseconds value, milliseconds limit) {
  return value >= milliseconds::zero() && value <= limit;
}

bool is_valid(const EndpointSettings& settings, const EndpointSpec& spec) {
  const milliseconds per_unit_limit =
      spec.unit_delay_limit ? kMaxDelayPerUnit : milliseconds::zero();
  return is_within(settings.max_delay, spec.delay_limit) &&
         is_within(settings.min_delay, settings.max_delay) &&
         is_within(settings.delay_per_unit, per_unit_limit) &&
         is_rate(settings.reset_rate);
}

bool is_valid(const TargetSettings& settings, const TargetSpec& spec) {
  // 合計に誤差の余裕は要らない。
  // 0.9 と 0.1 のように、10 進で足して 1 になる 2 つの率は、
  // double の足し算でもちょうど 1 に丸まる
  return is_within(settings.max_delay, kMaxDelay) &&
         is_within(settings.min_delay, settings.max_delay) &&
         is_rate(settings.error_rate) && is_rate(settings.timeout_rate) &&
         is_rate(settings.error_rate + settings.timeout_rate) &&
         (spec.timeout || settings.timeout_rate == 0.0);
}

// 上限を超えるときは掛けないので、units が大きくてもあふれない
milliseconds proportional_delay(milliseconds per_unit, std::int64_t units,
                                milliseconds limit) {
  if (per_unit == milliseconds::zero()) {
    return milliseconds::zero();
  }
  return units > limit / per_unit ? limit : per_unit * units;
}

// 残りがあれば 1 減らして true を返す
bool take_one(std::atomic<std::int64_t>& remaining) {
  std::int64_t value = remaining.load();
  while (value > 0) {
    if (remaining.compare_exchange_weak(value, value - 1)) {
      return true;
    }
  }
  return false;
}

// 引いた値 1 つを、エラーとタイムアウトの率で分ける。
// forced なら、引いた値によらずエラーにする。
CallResult choose_result(bool forced, const TargetSettings& settings,
                         double drawn) {
  if (forced || drawn < settings.error_rate) {
    return CallResult::kError;
  }
  if (drawn < settings.error_rate + settings.timeout_rate) {
    return CallResult::kTimeout;
  }
  return CallResult::kSuccess;
}

template <typename Map>
auto& find_known(Map& map, std::string_view name) {
  const auto found = map.find(name);
  if (found == map.end()) {
    throw std::invalid_argument("name is not in the injection list");
  }
  return found->second;
}

template <typename T>
void assign_if_set(T& value, const std::optional<T>& change) {
  value = change.value_or(value);
}

}  // namespace

Injection::Injection(Random& random, const EndpointSpecs& endpoints,
                     const TargetSpecs& targets)
    : random_(random), endpoints_(endpoints) {
  InjectionSettings defaults;
  for (const auto& [name, spec] : endpoints_) {
    if (!is_within(spec.delay_limit, kMaxDelay) ||
        !is_within(spec.unit_delay_limit.value_or(milliseconds::zero()),
                   kMaxDelay) ||
        !is_valid(spec.defaults, spec)) {
      throw std::invalid_argument("invalid endpoint spec: " + name);
    }
    defaults.endpoints.emplace(name, spec.defaults);
  }
  for (const auto& [name, spec] : targets) {
    if ((spec.timeout && *spec.timeout <= milliseconds::zero()) ||
        !is_valid(spec.defaults, spec)) {
      throw std::invalid_argument("invalid target spec: " + name);
    }
    targets_.try_emplace(name, spec);
    defaults.targets.emplace(name, spec.defaults);
  }
  settings_ = std::make_shared<const InjectionSettings>(std::move(defaults));
}

std::shared_ptr<const InjectionSettings> Injection::settings() const {
  const std::scoped_lock lock(mutex_);
  return settings_;
}

const EndpointSpec* Injection::find_endpoint(std::string_view endpoint) const {
  const auto found = endpoints_.find(endpoint);
  return found == endpoints_.end() ? nullptr : &found->second;
}

const TargetSpec* Injection::find_target(std::string_view target) const {
  const auto found = targets_.find(target);
  return found == targets_.end() ? nullptr : &found->second.spec;
}

std::int64_t Injection::fail_next(std::string_view target) const {
  return find_known(targets_, target).fail_next.load();
}

EndpointDecision Injection::decide_endpoint(const InjectionSettings& settings,
                                            std::string_view endpoint,
                                            std::int64_t units) {
  const EndpointSpec& spec = find_known(endpoints_, endpoint);
  const EndpointSettings& current = find_known(settings.endpoints, endpoint);
  if (units < 0) {
    throw std::invalid_argument("units must not be negative");
  }

  // 値が使われない設定でも、必ず両方を引く
  const milliseconds selected{
      random_.uniform(std::string("latency:").append(endpoint),
                      current.min_delay.count(), current.max_delay.count())};
  const bool reset = random_.chance(std::string("reset:").append(endpoint),
                                    current.reset_rate);

  const milliseconds proportional =
      proportional_delay(current.delay_per_unit, units,
                         spec.unit_delay_limit.value_or(milliseconds::zero()));
  return {.delay = std::min(selected + proportional, kMaxDelay),
          .reset = reset};
}

CallDecision Injection::decide_call(const InjectionSettings& settings,
                                    std::string_view target) {
  Target& known = find_known(targets_, target);
  const TargetSettings& current = find_known(settings.targets, target);

  // fail_next やタイムアウトで結果が決まるときも、必ず両方を引く
  const milliseconds selected{
      random_.uniform(std::string("call_latency:").append(target),
                      current.min_delay.count(), current.max_delay.count())};
  const double drawn =
      random_.fraction(std::string("call_result:").append(target));
  // タイムアウトになる呼び出しでも、残りの回数は減らす
  const bool forced = take_one(known.fail_next);

  const CallResult result = choose_result(forced, current, drawn);
  const std::optional<milliseconds>& timeout = known.spec.timeout;
  if (timeout && (result == CallResult::kTimeout || selected >= *timeout)) {
    return {.result = CallResult::kTimeout, .delay = *timeout};
  }
  return {.result = result, .delay = selected};
}

ChangeResult Injection::change_endpoint(std::string_view endpoint,
                                        const EndpointChange& change) {
  const auto spec = endpoints_.find(endpoint);
  if (spec == endpoints_.end()) {
    return ChangeResult::kUnknownName;
  }
  // 使えない項目は、0 でも指定させない
  if (change.delay_per_unit && !spec->second.unit_delay_limit) {
    return ChangeResult::kInvalidValue;
  }

  const std::scoped_lock lock(mutex_);
  auto next = std::make_shared<InjectionSettings>(*settings_);
  EndpointSettings& changed = find_known(next->endpoints, endpoint);
  assign_if_set(changed.min_delay, change.min_delay);
  assign_if_set(changed.max_delay, change.max_delay);
  assign_if_set(changed.delay_per_unit, change.delay_per_unit);
  assign_if_set(changed.reset_rate, change.reset_rate);
  if (!is_valid(changed, spec->second)) {
    return ChangeResult::kInvalidValue;
  }
  settings_ = std::move(next);
  return ChangeResult::kChanged;
}

ChangeResult Injection::change_target(std::string_view target,
                                      const TargetChange& change) {
  const auto known = targets_.find(target);
  if (known == targets_.end()) {
    return ChangeResult::kUnknownName;
  }
  // 使えない項目は、0 でも指定させない
  if ((change.timeout_rate && !known->second.spec.timeout) ||
      change.fail_next.value_or(0) < 0) {
    return ChangeResult::kInvalidValue;
  }

  const std::scoped_lock lock(mutex_);
  auto next = std::make_shared<InjectionSettings>(*settings_);
  TargetSettings& changed = find_known(next->targets, target);
  assign_if_set(changed.min_delay, change.min_delay);
  assign_if_set(changed.max_delay, change.max_delay);
  assign_if_set(changed.error_rate, change.error_rate);
  assign_if_set(changed.timeout_rate, change.timeout_rate);
  if (!is_valid(changed, known->second.spec)) {
    return ChangeResult::kInvalidValue;
  }
  if (change.fail_next) {
    known->second.fail_next.store(*change.fail_next);
  }
  settings_ = std::move(next);
  return ChangeResult::kChanged;
}

void Injection::restore_endpoints() {
  const std::scoped_lock lock(mutex_);
  auto next = std::make_shared<InjectionSettings>(*settings_);
  for (auto& [name, settings] : next->endpoints) {
    settings = find_known(endpoints_, name).defaults;
  }
  settings_ = std::move(next);
}

void Injection::restore_targets() {
  const std::scoped_lock lock(mutex_);
  auto next = std::make_shared<InjectionSettings>(*settings_);
  for (auto& [name, settings] : next->targets) {
    Target& target = find_known(targets_, name);
    settings = target.spec.defaults;
    target.fail_next.store(0);
  }
  settings_ = std::move(next);
}

}  // namespace ghost::sim
