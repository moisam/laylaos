#!/bin/bash

#####################################
# Definitions
#####################################

LINUX_VERSION="7.3-rc6"
LINUX_LINK="https://github.com/torvalds/linux/archive/refs/tags/v${LINUX_VERSION}.tar.gz"
LINUX_NAME="linux-${LINUX_VERSION}"
LINUX_ZIP_FILE="${LINUX_NAME}.tar.gz"
LINUX_PATCH_FILE="linux.diff"

MBEDTLS_VERSION="4.2.0"
MBEDTLS_LINK="https://github.com/Mbed-TLS/mbedtls/releases/download/mbedtls-${MBEDTLS_VERSION}/mbedtls-${MBEDTLS_VERSION}.tar.bz2"
MBEDTLS_NAME="mbedtls-${MBEDTLS_VERSION}"
MBEDTLS_ZIP_FILE="${MBEDTLS_NAME}.tar.gz"

ORIG_CWD=`pwd`

# process arguments
i=1
j=$#

HOST=
KERNEL_CC=
SYSROOT=

while [ $i -le $j ]
do
    arg="$1"
    name=${arg%%=*}
    val=${arg#*=}

    case $name in
        HOST)
            HOST=$val
            ;;
        KERNEL_CC)
            KERNEL_CC=$val
            ;;
        SYSROOT)
            SYSROOT=$val
            ;;
    esac
    
    i=$((i + 1))
    shift 1
done

#####################################
# Helper functions
#####################################

exit_failure()
{
    echo $1
    cd ${ORIG_CWD}
    exit 1
}

download_and_extract()
{
    echo "   ==> Downloading ${2}"

    wget -t=500 -O "${1}" "${2}"

    [ $? -ne 0 ] && exit_failure "$0: failed to download ${2}"

    echo "   ==> Extracting ${1}"

    tar -xf "${1}" || exit_failure "$0: failed to extract ${1}"

    echo "   ==> Removing ${1}"

    rm ${1}
}

print_usage()
{
    echo "Missing argument: ${1}"
    echo
    echo "Usage:"
    echo "$0 HOST={x86_64|i386} KERNEL_CC=compiler-path SYSROOT=/path/to/sysroot"
    exit 1
}

#####################################
# Sanity checks
#####################################

if [ "x${HOST}" == "x" ]; then
    print_usage "HOST"
fi

if [ "x${KERNEL_CC}" == "x" ]; then
    print_usage "KERNEL_CC"
fi

if [ "x${SYSROOT}" == "x" ]; then
    print_usage "SYSROOT"
fi

#####################################
# Prepare the build
#####################################

echo "   ==> Preparing build tree"

mkdir build
cd build || exit_failure "$0: build directory ${LINUX_NAME}/build does not exist!"

#####################################
# Download the sources
#####################################

download_and_extract "${LINUX_ZIP_FILE}" "${LINUX_LINK}"
download_and_extract "${MBEDTLS_ZIP_FILE}" "${MBEDTLS_LINK}"

[ -d ${LINUX_NAME} ] || exit_failure "$0: source directory ${LINUX_NAME} does not exist!"
[ -d ${MBEDTLS_NAME} ] || exit_failure "$0: source directory ${MBEDTLS_NAME} does not exist!"

#####################################
# Prepare the build
#####################################

echo "   ==> Patching Linux source files"

patch -i ${ORIG_CWD}/${LINUX_PATCH_FILE} -p0 || exit_failure "$0: patch failed"

echo "   ==> Populating local include/ directory"

mkdir -p include/asm
mkdir -p include/asm-generic
mkdir -p include/generated
mkdir -p include/linux

cp ${LINUX_NAME}/include/asm-generic/device.h include/asm/
cp ${LINUX_NAME}/include/asm-generic/param.h include/asm/
cp ${LINUX_NAME}/include/asm-generic/rwonce.h include/asm/
cp ${LINUX_NAME}/include/asm-generic/bug.h include/asm/
cp ${LINUX_NAME}/include/asm-generic/param.h include/asm/
cp ${LINUX_NAME}/include/asm-generic/mmiowb.h include/asm/
cp ${LINUX_NAME}/include/asm-generic/kmap_size.h include/asm/
cp ${LINUX_NAME}/include/asm-generic/early_ioremap.h include/asm/
cp ${LINUX_NAME}/include/asm-generic/local64.h include/asm/

cp ${LINUX_NAME}/include/uapi/asm-generic/types.h include/asm/
cp ${LINUX_NAME}/include/uapi/asm-generic/errno.h include/asm/
cp ${LINUX_NAME}/include/uapi/asm-generic/ioctl.h include/asm/
cp ${LINUX_NAME}/include/uapi/asm-generic/resource.h include/asm/
cp ${LINUX_NAME}/include/uapi/asm-generic/fcntl.h include/asm/
cp ${LINUX_NAME}/include/uapi/asm-generic/socket.h include/asm/
cp ${LINUX_NAME}/include/uapi/asm-generic/sockios.h include/asm/
cp ${LINUX_NAME}/include/uapi/asm-generic/ipcbuf.h include/asm/
cp ${LINUX_NAME}/include/uapi/asm-generic/poll.h include/asm/

touch include/asm/unistd_64.h
touch include/asm/unistd_64_x32.h
touch include/asm/unistd_32_ia32.h

echo "   ==> Copying MBedTLS source files"

mv ${MBEDTLS_NAME} ./mbedtls

cp ./mbedtls/tf-psa-crypto/drivers/builtin/include/mbedtls/private/aes.h ./mbedtls/
cp ./mbedtls/tf-psa-crypto/drivers/builtin/include/mbedtls/private/cmac.h ./mbedtls/
cp ./mbedtls/tf-psa-crypto/drivers/builtin/include/mbedtls/private/ccm.h ./mbedtls/
cp ./mbedtls/tf-psa-crypto/drivers/builtin/include/mbedtls/private/cipher.h ./mbedtls/

echo "   ==> Copying glue layer source files"

cp -v ${ORIG_CWD}/glue/laylaos*.c ./
cp -v ${ORIG_CWD}/glue/*.h ./
cp -v ${ORIG_CWD}/glue/Makefile ./
cp -vR ${ORIG_CWD}/include/* ./include/

echo "   ==> Fixing glue layer source files"

sed -i "s~src/wireless/core.h~linux-7.3-rc6/net/wireless/core.h~" ./laylaos_dev.c

#####################################
# Build and clean
#####################################

make HOST=${HOST} KERNEL_CC=${KERNEL_CC} LINUX_VERSION=${LINUX_VERSION} SYSROOT=${SYSROOT} \
    || exit_failure "$0: build failed"

cp ath9k.o ${ORIG_CWD}/ || exit_failure "$0: failed to copy module"

cd ${ORIG_CWD}/

rm -rf build/

echo "   ==> Done!"

