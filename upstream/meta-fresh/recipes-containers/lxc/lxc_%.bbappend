# The container shares the network namespace: no bridge, no dnsmasq.
RDEPENDS:${PN}:remove:fresh = "dnsmasq"
