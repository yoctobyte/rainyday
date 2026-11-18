#!/bin/sh
: "${R:?R: the work directory (netbsd/, buildrump.sh/, gccbuild/, scripts/, shim/)}"
# usage: mk.sh makefile target logname
cd $R/gccbuild/obj && nice -n 19 $R/gccbuild/tools/bin/brrumpmake -k -j3 -f "$1" obj > $R/gccbuild/$3.obj.log 2>&1
cd $R/gccbuild/obj && nice -n 19 $R/gccbuild/tools/bin/brrumpmake -k -j3 -f "$1" "$2" > $R/gccbuild/$3.log 2>&1; echo rc=$?
grep -n -E "error:|Error code|don't know" $R/gccbuild/$3.log | head -30 | cut -c1-300
