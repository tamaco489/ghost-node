# check=error=true

# 土台のイメージ。タグとダイジェストは一緒に変える
FROM ubuntu:26.04@sha256:a8417def3fc37c2d8cf513fe69ef871d415a45a27847779fae461c5047710edd AS base

# C++ のビルド、テスト、検査に使う道具。
# ソースは入れず、実行するときにマウントする
FROM base AS toolchain
RUN apt-get update \
  && apt-get install -y --no-install-recommends \
    ca-certificates \
    ccache \
    clang-21 \
    clang-format-21 \
    clang-tidy-22 \
    clang-tools-22 \
    cmake \
    git \
    libclang-rt-21-dev \
    libcurl4-openssl-dev \
    libpq-dev \
    libstdc++-15-dev \
    llvm-21 \
    ninja-build \
    pkg-config \
    python3 \
  && rm -f /var/lib/apt/lists/*_* \
  && ln -s /usr/bin/run-clang-tidy-22 /usr/local/bin/run-clang-tidy \
  && ln -s /usr/bin/clang-query-22 /usr/local/bin/clang-query
# バージョンの付かない名前で呼べるようにする。
# 例は、clang++、clang-format、llvm-symbolizer。
# clang-tidy と clang-query だけは 22 を使う。
# 22 の clang-tidy はシステムヘッダーを解析しないので速い。
# clang-query も 22 にするのは、clang-tidy とバージョンをそろえるため。
# 依存で 22 のコンパイラーも入るが、使わない。
# scripts/ が呼ぶ run-clang-tidy と clang-query は、上で 22 のものにつないでいる
# DOC: https://releases.llvm.org/22.1.0/tools/clang/tools/extra/docs/ReleaseNotes.html
ENV PATH="/usr/lib/llvm-21/bin:${PATH}" \
  CC=clang \
  CXX=clang++
WORKDIR /workspace

# 実行用のイメージに入れる、サニタイザーなしの実行ファイルを作る
FROM toolchain AS build
COPY CMakeLists.txt CMakePresets.json ./
COPY cmake ./cmake
COPY libs ./libs
# テストは作らないので、GoogleTest も取得しない
RUN cmake --preset release -D BUILD_TESTING=OFF \
  && cmake --build --preset release --target ghost_app

FROM base AS runtime
RUN apt-get update \
  && apt-get install -y --no-install-recommends libpq5 libstdc++6 \
  && rm -f /var/lib/apt/lists/*_*
COPY --from=build --chmod=0755 /workspace/build/release/libs/app/ghost-node /usr/local/bin/ghost-node
USER 10001:10001
EXPOSE 18080 19090
ENTRYPOINT ["/usr/local/bin/ghost-node"]
