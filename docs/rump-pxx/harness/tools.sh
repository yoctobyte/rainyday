#!/bin/sh
: "${R:?R: the work directory (netbsd/, buildrump.sh/, gccbuild/, scripts/, shim/)}"
cd $R/gccbuild && nice -n 19 sh $R/buildrump.sh/buildrump.sh -s $R/netbsd -o $R/gccbuild/obj -d $R/gccbuild/dest -T $R/gccbuild/tools -j3 "$@" > $R/gccbuild/$1.log 2>&1; echo rc=$?; grep -n -i "cannot open\|error" $R/gccbuild/$1.log | grep -v -- "-Werror\|errtrans\|rumpuser_err\|err\.c\|errno" | head -20 | cut -c1-300; tail -3 $R/gccbuild/$1.log | cut -c1-300
