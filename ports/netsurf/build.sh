#!/bin/bash

#
# Script to download and build netsurf
#

DOWNLOAD_NAME="netsurf"
DOWNLOAD_VERSION="3.11"
PATCH_FILE=${DOWNLOAD_NAME}.diff
CWD=`pwd`

# where the downloaded and extracted source will end up
DOWNLOAD_SRCDIR="${DOWNLOAD_PORTS_PATH}/${DOWNLOAD_NAME}"

# get common funcs
source ../common.sh

# check for an existing compile
check_existing ${DOWNLOAD_NAME} ${CROSSCOMPILE_SYSROOT_PATH}/usr/bin/nsqt

# basic definitions
export NETSURF_TARGET=laylaos
export NETSURF_PREFIX=${CROSSCOMPILE_SYSROOT_PATH}

echo " ==> Downloading ${DOWNLOAD_NAME}"
echo " ==> Download will be saved in ${DOWNLOAD_PORTS_PATH}"
mkdir ${DOWNLOAD_SRCDIR}
cd ${DOWNLOAD_SRCDIR}

# get the sources
git clone git://git.netsurf-browser.org/buildsystem.git || exit 1
git clone git://git.netsurf-browser.org/libwapcaplet.git || exit 1
git clone git://git.netsurf-browser.org/libparserutils.git || exit 1
git clone git://git.netsurf-browser.org/libhubbub.git || exit 1
git clone git://git.netsurf-browser.org/libcss.git || exit 1
git clone git://git.netsurf-browser.org/libdom.git || exit 1
git clone git://git.netsurf-browser.org/libnsbmp.git || exit 1
git clone git://git.netsurf-browser.org/libnsgif.git || exit 1
git clone git://git.netsurf-browser.org/libsvgtiny.git || exit 1
git clone git://git.netsurf-browser.org/nsgenbind.git || exit 1
git clone git://git.netsurf-browser.org/netsurf.git || exit 1
git clone git://git.netsurf-browser.org/libnsutils.git || exit 1
git clone git://git.netsurf-browser.org/libutf8proc.git || exit 1

# patch and copy our extra files
echo " ==> Patching ${DOWNLOAD_NAME}"
echo " ==> Downloaded source is in ${DOWNLOAD_PORTS_PATH}"
cp ${CWD}/Makefile.config ${DOWNLOAD_SRCDIR}/netsurf/ || exit 1

patch -i ${CWD}/${PATCH_FILE} -p0 || exit 1

# prep some stuff for the Qt frontend build
COMPONENT_ORDER="libwapcaplet libparserutils libhubbub libcss libdom libnsbmp libnsgif libsvgtiny libnsutils libutf8proc"
MYNAME=`uname -s`

if [ "${MYNAME}" == "LaylaOS" ]; then
    QT_MOC=moc
    QT_RCC=rcc
else
    if [ -z "${HOST_QT6_FOR_CROSSCOMPILE}" ]; then
        echo
        echo "You must set \$HOST_QT6_FOR_CROSSCOMPILE to the path of your host"
        echo "Qt6 installation. This, unfortunately, has to be the same version we need"
        echo "to compile LaylaOS. See ports/Qt6/build.sh for the required Qt6 version."
        echo
        exit 1
    fi

    QT_MOC=${HOST_QT6_FOR_CROSSCOMPILE}/libexec/moc
    QT_RCC=${HOST_QT6_FOR_CROSSCOMPILE}/libexec/rcc
fi

#source ./env.sh

# prep the build system
cd buildsystem
make PREFIX=$NETSURF_PREFIX install || exit 1
cd ..

# build dependencies
for lib in $COMPONENT_ORDER; do
    echo "=== Building $lib ==="
    cd $lib
    make PREFIX=$NETSURF_PREFIX TARGET=$NETSURF_TARGET install || exit 1
    cd ..
done

# this particular lib has to be built using the host system's gcc as it needs to
# be run on the host, not the target, system:
echo "=== Building nsgenbind ==="
cd nsgenbind
CC=gcc CFLAGS="" make PREFIX=$NETSURF_PREFIX/usr install
cd ..

# build netsurf
echo "=== Building netsurf ==="
cd netsurf

mkdir -p build/${MYNAME}-qt

COMMON_C_CXX_FLAGS="-I$NETSURF_PREFIX/usr/include -I$NETSURF_PREFIX/usr/Qt-6.11/include -I$NETSURF_PREFIX/usr/Qt-6.11/include/QtCore -I$NETSURF_PREFIX/usr/Qt-6.11/include/QtWidgets -I$NETSURF_PREFIX/usr/Qt-6.11/include/QtGui -fPIC -Dnsqt -DNETSURF_HOMEPAGE=\\\"about:welcome\\\" -DNETSURF_BUILTIN_LOG_FILTER=\\\"level:WARNING\\\" -DNETSURF_BUILTIN_VERBOSE_FILTER=\\\"level:VERBOSE\\\" -DWITH_CURL -DWITH_OPENSSL -DWITH_BMP -DWITH_GIF -DWITH_JPEG -DWITH_PNG -DWITH_NS_SVG -DWITH_WEBP"

V=1 make MOC=$QT_MOC RCC=$QT_RCC \
    NSGENBIND=$NETSURF_PREFIX/usr/bin/nsgenbind \
    PREFIX=$NETSURF_PREFIX/usr TARGET=$NETSURF_TARGET \
    CFLAGS="$COMMON_C_CXX_FLAGS" \
    CXXFLAGS="$COMMON_C_CXX_FLAGS -DQT_RESPATH=\\\"/usr/share/netsurf/:./frontends/qt/res/\\\" " \
    LDFLAGS="-L$NETSURF_PREFIX/usr/lib -L$NETSURF_PREFIX/usr/Qt-6.11/lib -lQt6Widgets -lQt6Gui -lQt6Core -lsvgtiny -ldom -lexpat -lcss -lhubbub -lnsbmp -lnsgif -lnsutils -lparserutils -lwapcaplet -lcurl -lssl -lcrypto -lpng -ljpeg -lwebp -liconv -lzstd -lz -lstdc++" \
    || exit 1

# copy executable
cp nsqt $NETSURF_PREFIX/usr/bin/

# copy resources
mkdir -p $NETSURF_PREFIX/usr/share/netsurf/
cp -vR resources/* $NETSURF_PREFIX/usr/share/netsurf/

# Qt cannot handle the svg versions, so copy the png versions of these
cp resources/icons/24x24/actions/page-info-*.png $NETSURF_PREFIX/usr/share/netsurf/icons/

# remove host nsgenbind library
rm $NETSURF_PREFIX/usr/bin/nsgenbind

# Clean up
cd ${CWD}
rm -rf ${DOWNLOAD_SRCDIR}

echo " ==>"
echo " ==> Finished building ${DOWNLOAD_NAME}"
echo " ==>"

