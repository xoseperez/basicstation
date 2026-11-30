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

TD=../..
include ${TD}/setup.gmk

# The mbedTLS release to build against, as in its tag without the prefix:
# 2.28.x, or 3.6.x and later. Override it on the command line or in the
# environment, e.g. MBEDTLS_VERSION=3.6.8 make platform=linux variant=std
MBEDTLS_VERSION ?= 2.28.10
export MBEDTLS_VERSION

# One source copy per version. Variants share this folder, so with a single
# copy a build at one version would re-clone it under a variant still built
# against another.
PLT=platform-${platform}-${MBEDTLS_VERSION}

MBEDINC = ${TD}/${BD}/include/mbedtls
PSAINC  = ${TD}/${BD}/include/psa
MBEDLIBFILES = $(patsubst -l%, ${TD}/${BD}/lib/lib%.a, ${MBEDLIBS})
STAMP   = ${TD}/${BD}/mbedtls.version

# A build folder records the version it was built against. When that changes,
# remove what the old version left there before anything is built: its
# headers, its libraries, and station's objects compiled against them. Left
# in place, 2.28-only headers such as net.h would hide an include that no
# longer exists, and objects built for one version would link against the
# other's libraries. This runs while the makefile is read, before the
# wildcards below look at installed files, and the top-level build runs deps
# before station's own objects.
ifeq (,$(filter clean super-clean,${MAKECMDGOALS}))
_ := $(shell if [ "$$(cat ${STAMP} 2>/dev/null)" != "${MBEDTLS_VERSION}" ]; then \
	rm -rf ${MBEDINC} ${PSAINC} ${MBEDLIBFILES} ${TD}/${BD}/lib/libs2core.a \
	       ${TD}/${BD}/s2core/*.o ${TD}/${BD}/s2core/*.d ${TD}/${BD}/s2core/*.gc?? \
	       ${TD}/${BD}/bin/station; \
	mkdir -p ${TD}/${BD} && echo ${MBEDTLS_VERSION} > ${STAMP}; fi)
endif

HFILES = $(notdir $(wildcard ${PLT}/include/mbedtls/*.h))
# 3.x headers include PSA ones (mbedtls/config_psa.h needs psa/crypto_legacy.h),
# and 2.28 ships include/psa as well
PSAFILES = $(notdir $(wildcard ${PLT}/include/psa/*.h))
ARTEFACTS = ${MBEDLIBFILES} \
	${MBEDINC} \
	$(patsubst %, ${MBEDINC}/%, ${HFILES}) \
	${PSAINC} \
	$(patsubst %, ${PSAINC}/%, ${PSAFILES})

all: $(if ${HFILES},${ARTEFACTS},${PLT})

${MBEDINC} ${PSAINC}:
	@mkdir -p $@

${PLT}/library/%.a: ${PLT}/Makefile
	${MAKE} -C ${PLT} lib CC="${CC}" AR="${AR}" LD="${LD}" CFLAGS="-Wall -std=gnu11"

${TD}/${BD}/lib/%.a: ${PLT}/library/%.a
	@mkdir -p ${@D}
	@echo "  CP    ${<F} -> $@"
	@cp $< $@

${MBEDINC}/%.h: ${PLT}/include/mbedtls/%.h
	@echo "  CP    ${<F} -> $@"
	@cp $< $@

${PSAINC}/%.h: ${PLT}/include/psa/%.h
	@echo "  CP    ${<F} -> $@"
	@cp $< $@

${PLT}: prep.sh
	platform=${platform} variant=${variant} ./prep.sh
	$(MAKE) --no-print-directory all platform=${platform} variant=${variant}

clean:
	rm -rf ${ARTEFACTS} ${STAMP}
	if [ -d ${PLT} ]; then ${MAKE} -C ${PLT} clean; fi

super-clean: clean
	rm -rf git-repo git-repo-* platform-*

.PHONY: prepare all clean super-clean
