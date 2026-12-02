FROM arm64v8/alpine:3.22
RUN apk add --no-cache weston-clients mesa-egl mesa-gles mesa-dri-gallium mesa-vulkan-swrast \
    vulkan-loader wayland-libs-egl xkeyboard-config
ENV VK_ICD_FILENAMES=/usr/share/vulkan/icd.d/lvp_icd.aarch64.json
ENTRYPOINT ["timeout","-s","KILL","4","weston-simple-egl"]
