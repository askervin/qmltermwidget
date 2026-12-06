# Tests for the detection of scrolled screen regions (smooth scrolling).
#
# Build and run:
#   mkdir build && cd build
#   qmake6 ../smoothscroll.pro && make && ./tst_smoothscroll
#
# The test links the terminal emulation directly, so that it can feed
# escape sequences, including sessions recorded from real applications
# (see record.py), to the emulation and check what is detected between
# the displayed images.
#
# To see what happens in the recorded sessions:
#   SMOOTHSCROLL_VERBOSE=1 ./tst_smoothscroll -maxwarnings 0 recordedSessions
# Levels 2 and 3 also print the images before and after each action and
# each update of the display.

TEMPLATE = app
TARGET = tst_smoothscroll
QT += testlib qml quick widgets
CONFIG += console testcase
CONFIG -= app_bundle

DEFINES += HAVE_POSIX_OPENPT HAVE_SYS_TIME_H
DEFINES += RECORDINGS_DIR=\\\"$$PWD/recordings\\\"

include(../../lib.pri)

INCLUDEPATH += $$PWD/../../lib

SOURCES += tst_smoothscroll.cpp
