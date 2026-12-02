FROM arm64v8/alpine:3.22
RUN apk add --no-cache labwc foot weston weston-terminal xkeyboard-config font-dejavu mesa-dri-gallium mesa-egl
ENV WLR_BACKENDS=wayland WLR_RENDERER=pixman WLR_NO_HARDWARE_CURSORS=1 LIBSEAT_BACKEND=noop XKB_DEFAULT_LAYOUT=us
ENTRYPOINT ["timeout","-s","KILL","10"]
