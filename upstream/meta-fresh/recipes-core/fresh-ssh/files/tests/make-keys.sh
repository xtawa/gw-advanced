#!/bin/sh
# make-keys.sh DIR: the keys test-key wants
set -eu
mkdir -p "$1"
cd "$1"
key() { name=$1; shift; [ -f "$name" ] || ssh-keygen -q -N '' -C me@here -f "$name" "$@"; ssh-keygen -l -f "$name.pub" | cut -d' ' -f2 > "$name.fp"; }
key ed25519 -t ed25519
for b in 256 384 521; do key ecdsa$b -t ecdsa -b $b; done
for b in 2048 3072 4096; do key rsa$b -t rsa -b $b; done
[ -f pem ] || ssh-keygen -q -N '' -m PEM -t rsa -b 2048 -f pem
key ca -t ed25519
[ -f cert ] || ssh-keygen -q -N '' -t ed25519 -f cert
ssh-keygen -q -s ca -I x -n root cert.pub
