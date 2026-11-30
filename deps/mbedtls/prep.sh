#!/bin/bash

# --- Revised 3-Clause BSD License ---
# Copyright Semtech Corporation 2022. All rights reserved.
#
# Redistribution and use in source and binary forms, with or without modification,
# are permitted provided that the following conditions are met:
#
#     * Redistributions of source code must retain the above copyright notice,
#       this list of conditions and the following disclaimer.
#     * Redistributions in binary form must reproduce the above copyright notice,
#       this list of conditions and the following disclaimer in the documentation
#       and/or other materials provided with the distribution.
#     * Neither the name of the Semtech corporation nor the names of its
#       contributors may be used to endorse or promote products derived from this
#       software without specific prior written permission.
#
# THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS" AND
# ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED
# WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
# DISCLAIMED. IN NO EVENT SHALL SEMTECH CORPORATION. BE LIABLE FOR ANY DIRECT,
# INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING,
# BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
# DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF
# LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE
# OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF
# ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.

set -e
cd $(dirname $0)

if [[ -z "$platform" ]] || [[ -z "$variant" ]] || [[ -z "$MBEDTLS_VERSION" ]]; then
    echo "Expecting env vars platform/variant/MBEDTLS_VERSION to be set - comes naturally if called from a makefile"
    echo "If calling manually try: variant=tests platform=nix MBEDTLS_VERSION=2.28.10 $0"
    exit 1
fi

V=$MBEDTLS_VERSION
URL=https://github.com/Mbed-TLS/mbedtls.git
REPO=git-repo-$V
PLT=platform-$platform-$V

# Whether a clone's HEAD is exactly release V, tagged v<V> or mbedtls-<V>.
# The whole tag must match: a substring test would let a clone of 2.28.10
# pass for 2.28.1.
at_release () {
    git -C "$1" tag --points-at HEAD 2>/dev/null | grep -qx -e "v$V" -e "mbedtls-$V"
}

# 3.x builds its library with files from the framework submodule
with_submodules () {
    if [[ -f "$1/.gitmodules" ]]; then
        git -C "$1" submodule update --init --depth 1
    fi
}

if [[ -d $REPO ]] && ! at_release $REPO; then
    echo "$REPO is not at mbedTLS $V - cloning it again"
    rm -rf $REPO platform-*-$V
fi
if [[ ! -d $REPO ]]; then
    # Some older releases only have the mbedtls-<V> tag
    tag=v$V
    if ! git ls-remote --exit-code --tags $URL refs/tags/$tag >/dev/null; then
        tag=mbedtls-$V
    fi
    git -c advice.detachedHead=false clone -b $tag --single-branch --depth 1 $URL $REPO
    with_submodules $REPO
fi

if [[ ! -d $PLT ]]; then
    git -c advice.detachedHead=false clone $REPO $PLT
    with_submodules $PLT
fi

cd $PLT
git reset --hard
# Station only builds the library. Cleaning the whole tree would also run the
# test makefile, which on 3.x lists generated test files with Python.
make -C library clean
