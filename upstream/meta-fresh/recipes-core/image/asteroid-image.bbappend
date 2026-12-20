# SSH is reachable over Wi-Fi: keys only.
IMAGE_FEATURES:remove:fresh = "allow-empty-password"

# The slot has its final size, and the root device has no node by its first-stage name.
IMAGE_INSTALL:remove:fresh = "resize-rootfs"
