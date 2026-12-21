SUMMARY = "Camera bring-up check for V4L2 capture devices"
DESCRIPTION = "Streams frames from a V4L2 capture node and reports frame timing, \
dropped, short and error-flagged frames, and per-channel raw statistics \
(black level, clipping, Gr/Gb balance) for Bayer, mono and YUV formats."
HOMEPAGE = "https://github.com/muneeb523/v4l2-camcheck"
SECTION = "multimedia"
LICENSE = "MIT"
LIC_FILES_CHKSUM = "file://src/camcheck.c;beginline=1;endline=1;md5=6ec41034e04432ee375d0e14fba596f4"

SRC_URI = "git://github.com/muneeb523/v4l2-camcheck.git;protocol=https;branch=main"
# Pinned for reproducible images. Use "${AUTOREV}" to follow the branch head.
SRCREV = "b45818acd5faa16a2a0255f9fd22f51180908264"
PV = "0.1+git"

# scarthgap (5.0). From styhead on, use S = "${UNPACKDIR}/git".
S = "${WORKDIR}/git"

# The default do_compile runs oe_runmake, which takes CC, CFLAGS and LDFLAGS
# from the environment.
do_install() {
	oe_runmake install DESTDIR=${D} PREFIX=${prefix}
}
