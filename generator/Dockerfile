FROM node:24-bookworm-slim AS runtime
WORKDIR /app
ENV HOST=0.0.0.0 PORT=3000 DATA_DIR=/data ANCHOR_BOARD=/app/anchor-board
RUN mkdir -p /data && chown node:node /data

FROM debian:bookworm-slim AS native
RUN apt-get update && apt-get install -y --no-install-recommends build-essential cmake \
    && rm -rf /var/lib/apt/lists/*
WORKDIR /src
COPY CMakeLists.txt anchor.cpp anchor.h fiducial.cpp fiducial.h board.cpp board-main.cpp direct-frame.cpp qr-webm.cpp vp8-prob.inc url-policy.cpp url-policy.h url-patterns.txt ./
COPY generator/shared/movie-footer.inc generator/shared/
COPY vendor/openvr.h vendor/zxing-cpp-2.3.0-core.tar.gz vendor/
COPY tests/anchor-tests.cpp tests/url-policy-tests.cpp tests/
COPY playback-clock.h scene-bounds.h scene-input.h ./
RUN cmake -S . -B /out -DCMAKE_BUILD_TYPE=Release \
    && cmake --build /out --parallel 4 \
    && ctest --test-dir /out --output-on-failure

FROM runtime AS app
COPY generator/package.json generator/package-lock.json generator/
RUN npm ci --prefix generator --omit=dev --ignore-scripts --no-audit --no-fund
COPY --from=native /out/anchor-board ./
COPY vendor/ZXing-LICENSE.txt vendor/ZXing-NOTICES.txt vendor/LICENSE licenses/
COPY LICENSE licenses/MPL-2.0.txt
COPY url-patterns.txt ./
COPY generator/*.mjs generator/
COPY generator/shared/ generator/shared/
USER node
EXPOSE 3000
CMD ["node", "generator/server.mjs"]

FROM node:24-bookworm-slim AS web-build
WORKDIR /app
COPY generator/package.json generator/package-lock.json ./
RUN npm ci --ignore-scripts --no-audit --no-fund
COPY generator/vite.config.mjs ./
COPY generator/web/ web/
COPY generator/shared/ shared/
RUN npm run build

FROM nginxinc/nginx-unprivileged:1.29-alpine AS web
ENV API_UPSTREAM=127.0.0.1:3000
COPY generator/nginx.conf.template /etc/nginx/templates/default.conf.template
COPY --from=web-build /app/dist/ /usr/share/nginx/html/
COPY LICENSE /usr/share/nginx/html/MPL-2.0.txt

FROM runtime AS test
# Only the tests use an independent decoder to verify the native VP8 output.
RUN apt-get update && apt-get install -y --no-install-recommends ffmpeg \
    && rm -rf /var/lib/apt/lists/*
USER node
COPY --from=app /app/ ./
COPY --from=native /out/anchor-tests ./
COPY generator/test/ generator/test/
RUN --network=none node --test generator/test/*.test.mjs

FROM app AS production
