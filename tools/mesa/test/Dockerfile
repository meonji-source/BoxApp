FROM arm64v8/alpine:3.22
RUN apk add --no-cache weston-clients wayland-libs-egl libdrm zlib zstd-libs expat vulkan-loader \
    mesa-vulkan-swrast libstdc++ xkeyboard-config
COPY mesa-zink-musl-aarch64.tar.gz /tmp/m.tgz
RUN tar xzf /tmp/m.tgz -C / && rm /tmp/m.tgz && ls /opt/mesa/lib
ENV VK_ICD_FILENAMES=/usr/share/vulkan/icd.d/lvp_icd.aarch64.json \
    LD_LIBRARY_PATH=/opt/mesa/lib LIBGL_DRIVERS_PATH=/opt/mesa/lib/dri LIBGL_KOPPER_DRI2=1 LIBGL_ALWAYS_SOFTWARE=1
ENTRYPOINT ["timeout","-s","KILL","4","weston-simple-egl"]
