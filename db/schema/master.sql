-- マスターの表。id は CSV の値を入れるので、番号を自動で振らない。

DROP TABLE IF EXISTS items;
CREATE TABLE items (
  id bigint PRIMARY KEY,
  name text NOT NULL,
  category text NOT NULL,
  rarity smallint NOT NULL,
  max_stack int NOT NULL,
  stamina_recovery int,
  CONSTRAINT chk_items_name CHECK (name <> ''),
  CONSTRAINT chk_items_category CHECK (category IN ('weapon', 'armor', 'material', 'consumable')),
  CONSTRAINT chk_items_rarity CHECK (rarity BETWEEN 1 AND 5),
  CONSTRAINT chk_items_max_stack CHECK (max_stack >= 1),
  -- CHECK は NULL を通すので、IS NOT NULL も書く
  CONSTRAINT chk_items_stamina_recovery CHECK (
    CASE WHEN category = 'consumable'
      THEN stamina_recovery IS NOT NULL AND stamina_recovery >= 1
      ELSE stamina_recovery IS NULL
    END
  )
);
COMMENT ON TABLE items IS 'アイテム';
COMMENT ON COLUMN items.id IS 'アイテムの番号';
COMMENT ON COLUMN items.name IS '名前';
COMMENT ON COLUMN items.category IS '種類 (weapon / armor / material / consumable)';
COMMENT ON COLUMN items.rarity IS 'レアリティ (1〜5)';
COMMENT ON COLUMN items.max_stack IS '1 つの枠に重ねて持てる数';
COMMENT ON COLUMN items.stamina_recovery IS 'スタミナの回復量。NULL は consumable 以外で、回復に使えないことを表す';

DROP TABLE IF EXISTS quests;
CREATE TABLE quests (
  id bigint PRIMARY KEY,
  name text NOT NULL,
  stamina_cost int NOT NULL,
  CONSTRAINT chk_quests_name CHECK (name <> ''),
  CONSTRAINT chk_quests_stamina_cost CHECK (stamina_cost >= 1)
);
COMMENT ON TABLE quests IS 'クエスト';
COMMENT ON COLUMN quests.id IS 'クエストの番号';
COMMENT ON COLUMN quests.name IS '名前';
COMMENT ON COLUMN quests.stamina_cost IS '1 回で使うスタミナ';

DROP TABLE IF EXISTS quest_drops;
CREATE TABLE quest_drops (
  quest_id bigint NOT NULL,
  item_id bigint NOT NULL,
  probability int NOT NULL,
  min_quantity int NOT NULL,
  max_quantity int NOT NULL,
  PRIMARY KEY (quest_id, item_id),
  CONSTRAINT chk_quest_drops_probability CHECK (probability BETWEEN 0 AND 10000),
  CONSTRAINT chk_quest_drops_min_quantity CHECK (min_quantity >= 1),
  CONSTRAINT chk_quest_drops_quantity_range CHECK (min_quantity <= max_quantity)
);
COMMENT ON TABLE quest_drops IS 'クエストで落ちるアイテム';
COMMENT ON COLUMN quest_drops.quest_id IS 'クエストの番号 (quests.id)';
COMMENT ON COLUMN quest_drops.item_id IS '落ちるアイテムの番号 (items.id)';
COMMENT ON COLUMN quest_drops.probability IS '落ちる確率 (万分率、0〜10000)';
COMMENT ON COLUMN quest_drops.min_quantity IS '落ちたときの数の下限';
COMMENT ON COLUMN quest_drops.max_quantity IS '落ちたときの数の上限';

DROP TABLE IF EXISTS recipes;
CREATE TABLE recipes (
  id bigint PRIMARY KEY,
  output_item_id bigint NOT NULL,
  coins_cost bigint NOT NULL,
  success_rate int NOT NULL,
  CONSTRAINT chk_recipes_coins_cost CHECK (coins_cost >= 0),
  CONSTRAINT chk_recipes_success_rate CHECK (success_rate BETWEEN 0 AND 10000)
);
COMMENT ON TABLE recipes IS '合成のレシピ';
COMMENT ON COLUMN recipes.id IS 'レシピの番号';
COMMENT ON COLUMN recipes.output_item_id IS 'できるアイテムの番号 (items.id)';
COMMENT ON COLUMN recipes.coins_cost IS '1 回で使うコイン。0 は無料';
COMMENT ON COLUMN recipes.success_rate IS '成功率 (万分率、0〜10000)';

DROP TABLE IF EXISTS recipe_materials;
CREATE TABLE recipe_materials (
  recipe_id bigint NOT NULL,
  item_id bigint NOT NULL,
  quantity int NOT NULL,
  PRIMARY KEY (recipe_id, item_id),
  CONSTRAINT chk_recipe_materials_quantity CHECK (quantity >= 1)
);
COMMENT ON TABLE recipe_materials IS '合成のレシピの素材';
COMMENT ON COLUMN recipe_materials.recipe_id IS 'レシピの番号 (recipes.id)';
COMMENT ON COLUMN recipe_materials.item_id IS '素材のアイテムの番号 (items.id)';
COMMENT ON COLUMN recipe_materials.quantity IS '1 回で使う数';

DROP TABLE IF EXISTS gachas;
CREATE TABLE gachas (
  id bigint PRIMARY KEY,
  starts_at timestamptz NOT NULL,
  ends_at timestamptz NOT NULL,
  price_single bigint NOT NULL,
  price_ten bigint NOT NULL,
  CONSTRAINT chk_gachas_period CHECK (starts_at < ends_at),
  CONSTRAINT chk_gachas_price_single CHECK (price_single >= 0),
  CONSTRAINT chk_gachas_price_ten CHECK (price_ten >= 0)
);
COMMENT ON TABLE gachas IS 'ガチャ';
COMMENT ON COLUMN gachas.id IS 'ガチャの番号';
COMMENT ON COLUMN gachas.starts_at IS '開始の日時';
COMMENT ON COLUMN gachas.ends_at IS '終了の日時';
COMMENT ON COLUMN gachas.price_single IS '1 回引くときの価格。0 は無料';
COMMENT ON COLUMN gachas.price_ten IS '10 回引くときの合計の価格。0 は無料';

DROP TABLE IF EXISTS gacha_items;
CREATE TABLE gacha_items (
  gacha_id bigint NOT NULL,
  item_id bigint NOT NULL,
  probability int NOT NULL,
  PRIMARY KEY (gacha_id, item_id),
  CONSTRAINT chk_gacha_items_probability CHECK (probability BETWEEN 0 AND 10000)
);
COMMENT ON TABLE gacha_items IS 'ガチャから出るアイテム';
COMMENT ON COLUMN gacha_items.gacha_id IS 'ガチャの番号 (gachas.id)';
COMMENT ON COLUMN gacha_items.item_id IS '出るアイテムの番号 (items.id)';
COMMENT ON COLUMN gacha_items.probability IS '出る確率 (万分率、0〜10000)';

DROP TABLE IF EXISTS login_bonus_rewards;
CREATE TABLE login_bonus_rewards (
  day int PRIMARY KEY,
  reward_type text NOT NULL,
  item_id bigint,
  quantity int NOT NULL,
  CONSTRAINT chk_login_bonus_rewards_day CHECK (day BETWEEN 1 AND 7),
  CONSTRAINT chk_login_bonus_rewards_reward_type CHECK (reward_type IN ('item', 'free_gems', 'coins')),
  CONSTRAINT chk_login_bonus_rewards_item_id CHECK ((reward_type = 'item') = (item_id IS NOT NULL)),
  CONSTRAINT chk_login_bonus_rewards_quantity CHECK (quantity >= 1)
);
COMMENT ON TABLE login_bonus_rewards IS 'ログインボーナスの報酬';
COMMENT ON COLUMN login_bonus_rewards.day IS '何日目か (1〜7)';
COMMENT ON COLUMN login_bonus_rewards.reward_type IS '報酬の種類 (item / free_gems / coins)';
COMMENT ON COLUMN login_bonus_rewards.item_id IS '報酬のアイテムの番号 (items.id)。NULL は報酬がアイテムではないことを表す';
COMMENT ON COLUMN login_bonus_rewards.quantity IS '報酬の数';

DROP TABLE IF EXISTS products;
CREATE TABLE products (
  id text PRIMARY KEY,
  paid_gems bigint NOT NULL,
  CONSTRAINT chk_products_id CHECK (id <> '' AND strpos(id, ':') = 0),
  CONSTRAINT chk_products_paid_gems CHECK (paid_gems >= 1)
);
COMMENT ON TABLE products IS '有償ジェムの商品';
COMMENT ON COLUMN products.id IS '商品の ID。: を含まない';
COMMENT ON COLUMN products.paid_gems IS '購入で増える有償ジェムの数';

DROP TABLE IF EXISTS limited_items;
CREATE TABLE limited_items (
  id bigint PRIMARY KEY,
  item_id bigint NOT NULL,
  price_paid_gems bigint NOT NULL,
  stock_total int NOT NULL,
  sale_starts_at timestamptz NOT NULL,
  sale_ends_at timestamptz NOT NULL,
  CONSTRAINT chk_limited_items_price_paid_gems CHECK (price_paid_gems >= 0),
  CONSTRAINT chk_limited_items_stock_total CHECK (stock_total >= 0),
  CONSTRAINT chk_limited_items_sale_period CHECK (sale_starts_at < sale_ends_at)
);
COMMENT ON TABLE limited_items IS '限定アイテム';
COMMENT ON COLUMN limited_items.id IS '限定アイテムの番号';
COMMENT ON COLUMN limited_items.item_id IS '売るアイテムの番号 (items.id)';
COMMENT ON COLUMN limited_items.price_paid_gems IS '価格 (有償ジェム)。0 は無料';
COMMENT ON COLUMN limited_items.stock_total IS '売る数の合計。0 は初めから売り切れ';
COMMENT ON COLUMN limited_items.sale_starts_at IS '販売を始める日時';
COMMENT ON COLUMN limited_items.sale_ends_at IS '販売を終える日時';

DROP TABLE IF EXISTS notices;
CREATE TABLE notices (
  id bigint PRIMARY KEY,
  title text NOT NULL,
  body text NOT NULL,
  published_at timestamptz NOT NULL,
  CONSTRAINT chk_notices_title CHECK (title <> ''),
  CONSTRAINT chk_notices_body CHECK (body <> '')
);
COMMENT ON TABLE notices IS 'お知らせ';
COMMENT ON COLUMN notices.id IS 'お知らせの番号';
COMMENT ON COLUMN notices.title IS '題名';
COMMENT ON COLUMN notices.body IS '本文';
COMMENT ON COLUMN notices.published_at IS '公開の日時';

DROP TABLE IF EXISTS events;
CREATE TABLE events (
  id bigint PRIMARY KEY,
  name text NOT NULL,
  type text NOT NULL,
  starts_at timestamptz NOT NULL,
  ends_at timestamptz NOT NULL,
  CONSTRAINT chk_events_name CHECK (name <> ''),
  CONSTRAINT chk_events_type CHECK (type IN ('ranking', 'raid', 'limited_sale')),
  CONSTRAINT chk_events_period CHECK (starts_at < ends_at)
);
COMMENT ON TABLE events IS 'イベント';
COMMENT ON COLUMN events.id IS 'イベントの番号';
COMMENT ON COLUMN events.name IS '名前';
COMMENT ON COLUMN events.type IS '種類 (ranking / raid / limited_sale)';
COMMENT ON COLUMN events.starts_at IS '開始の日時';
COMMENT ON COLUMN events.ends_at IS '終了の日時';

DROP TABLE IF EXISTS master_meta;
CREATE TABLE master_meta (
  version text NOT NULL,
  loaded_at timestamptz NOT NULL,
  CONSTRAINT chk_master_meta_version CHECK (char_length(version) = 12)
);
-- どの行でも同じ値の一意の索引で、2 行目を入れられないようにする。
-- UNIQUE の制約には式を書けない
CREATE UNIQUE INDEX uq_master_meta_single_row ON master_meta ((true));
COMMENT ON TABLE master_meta IS '投入したマスターの情報。1 行だけを持つ';
COMMENT ON COLUMN master_meta.version IS 'マスターのバージョン (12 文字)';
COMMENT ON COLUMN master_meta.loaded_at IS '投入の日時';
