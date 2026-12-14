# kar-ps5 build image: the PS5 Vulkan stack (PS5_VulkanTemplate, PS5_Vulkan, PS5_Mesa,
# PS5_PayloadSDK) on Arch Linux, the host PS5_Vulkan is developed and checked on.
#
# Nothing game-related goes into the image. The stack's checkouts and builds live in the
# /work volume, so a rebuild of the image does not throw away the RADV build.
FROM archlinux:base-devel

RUN pacman -Syu --noconfirm --needed \
        git curl wget unzip zip tar zstd xz rsync which file openssh \
        clang llvm lld libclc spirv-llvm-translator spirv-tools spirv-headers \
        glslang cmake ninja meson bison flex pkgconf expat zlib nasm \
        python python-pip python-mako python-markupsafe python-yaml python-packaging \
        python-ply python-numpy python-pillow \
    && pacman -Scc --noconfirm

# The stack's scripts expect a normal user with a home directory (they write into ~/.cache
# and ~/.local); root works, but a user keeps file ownership in the volume sane.
ARG UID=1000
ARG GID=1000
RUN groupadd -g "$GID" builder 2>/dev/null || true \
    && useradd -m -u "$UID" -g "$GID" -s /bin/bash builder \
    && mkdir -p /work && chown builder: /work
USER builder
WORKDIR /work
# new-title.py commits the new title to git; the container has no identity of its own.
ENV GIT_AUTHOR_NAME="kar-ps5 builder" GIT_AUTHOR_EMAIL="builder@kar-ps5.local" \
    GIT_COMMITTER_NAME="kar-ps5 builder" GIT_COMMITTER_EMAIL="builder@kar-ps5.local"

COPY --chown=builder:builder scripts/ /opt/kar-ps5/scripts/
COPY --chown=builder:builder probe/ /opt/kar-ps5/probe/

ENTRYPOINT ["/bin/bash", "/opt/kar-ps5/scripts/entry.sh"]
CMD ["help"]
