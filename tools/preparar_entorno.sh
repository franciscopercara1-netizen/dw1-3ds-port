#!/bin/bash
# Prepara desde cero el entorno para compilar el port de Digimon World a 3DS en un Linux Ubuntu 24.04.
# Sin el instalador de devkitPro (su servidor de paquetes no es accesible desde la nube): compilador ARM de
# Ubuntu + las piezas de devkitPro compiladas desde GitHub.
set -e
T=${DW_TOOLS:-$HOME/tools}
export DEVKITPRO=/opt/devkitpro DEVKITARM=/opt/devkitpro/devkitARM PATH=/opt/devkitpro/tools/bin:$PATH
N=$DEVKITARM/arm-none-eabi

# 1. Compilador ARM y herramientas de prueba
DEBIAN_FRONTEND=noninteractive apt-get install -y -qq gcc-arm-none-eabi binutils-arm-none-eabi libnewlib-arm-none-eabi \
    qemu-user valgrind imagemagick clang clang-tidy autoconf automake libtool gcc-multilib g++-multilib

# 2. Fuentes de devkitPro
mkdir -p $T && cd $T
for r in libctru citro3d 3dstools picasso general-tools devkitarm-rules devkitarm-crtls; do
    [ -d $r ] || git clone -q --depth 1 https://github.com/devkitPro/$r.git
done
[ -d newlib-dkp ] || git clone -q --depth 1 -b devkitPro https://github.com/devkitPro/newlib.git newlib-dkp

# 3. Estructura de devkitARM con el compilador de Ubuntu
mkdir -p $DEVKITARM/bin $DEVKITPRO/tools/bin
for t in /usr/bin/arm-none-eabi-*; do ln -sf $t $DEVKITARM/bin/; done
cp devkitarm-rules/*_rules devkitarm-rules/base_tools $DEVKITARM/
# devkitARM usa VFP por defecto y su propia newlib (sys/iosupport.h): el envoltorio lo replica
for t in gcc g++; do
    rm -f $DEVKITARM/bin/arm-none-eabi-$t
    printf '#!/bin/sh\nexec /usr/bin/arm-none-eabi-%s -mfpu=vfp -isystem %s/include -B%s/lib -L%s/lib "$@"\n' $t $N $N $N \
        > $DEVKITARM/bin/arm-none-eabi-$t
    chmod +x $DEVKITARM/bin/arm-none-eabi-$t
done

# 4. Herramientas de PC (3dsxtool, smdhtool, picasso, bin2s)
for d in 3dstools general-tools picasso; do
    (cd $d; [ -f autogen.sh ] && ./autogen.sh >/dev/null 2>&1 || true
     [ -f configure ] || autoreconf -fi >/dev/null 2>&1
     ./configure --prefix=$DEVKITPRO/tools >/dev/null && make -j16 >/dev/null && make install >/dev/null)
done

# 5. newlib de devkitPro (con libsysbase) para el ARM11 de la 3DS
mkdir -p newlib-build && cd newlib-build
CFLAGS_FOR_TARGET="-O2 -ffunction-sections -fdata-sections -march=armv6k -mtune=mpcore -mfloat-abi=hard -mfpu=vfp -mtp=soft" \
    ../newlib-dkp/configure --target=arm-none-eabi --prefix=$DEVKITARM --disable-newlib-supplied-syscalls \
    --enable-newlib-mb --disable-newlib-wide-orient --enable-newlib-io-long-long --enable-newlib-io-c99-formats \
    --enable-newlib-register-fini --disable-multilib --disable-nls >/dev/null
make -j16 all-target-newlib all-target-libgloss MAKEINFO=true >/dev/null
make install-target-newlib install-target-libgloss MAKEINFO=true >/dev/null
cd ..

# 6. Arranque de los .3dsx (crt0, specs, linker script)
cp devkitarm-crtls/3dsx.specs devkitarm-crtls/3dsx.ld $N/lib/
: > $N/lib/sync-dmb.specs
$DEVKITARM/bin/arm-none-eabi-gcc -march=armv6k -mfloat-abi=hard -x assembler-with-cpp -c devkitarm-crtls/3dsx_crt0.s -o $N/lib/3dsx_crt0.o

# 7. libctru y citro3d
(cd libctru/libctru && make -j16 install >/dev/null)
(cd citro3d && make -j16 install >/dev/null)
echo "Entorno listo. Al enlazar: -specs=3dsx.specs -Wl,--start-group -lcitro3d -lctru -lm -lsysbase -lc -lgcc -Wl,--end-group"
