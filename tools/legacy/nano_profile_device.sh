#!/bin/sh
# Install the diagnostic nano_j2me core on the Q10, or pull its profile log.
#
#   tools/nano_profile_device.sh install   # push the profiling core
#   tools/nano_profile_device.sh normal    # restore the normal core backup
#   tools/nano_profile_device.sh pull      # fetch nano_j2me_profile.log
#   tools/nano_profile_device.sh slog      # print core lines from slog2
#
# The profiling core is built with:
#   PROFILE_TIMING=1 tools/build_nano_j2me.sh
# and lands in dist/nano-j2me/nano_j2me_libretro_qnx-profile.so.  It logs one
# "prof ..." line every two seconds plus one line per frame that took 400 ms or
# more, both through RetroArch and into <save_dir>/nano_j2me_profile.log.
#
# Overridable environment:
#   Q10_HOST       default 100.74.248.99
#   Q10_KEY        default q10-root/keys/id_rsa.ppk
#   Q10_HOSTKEY    default the SHA256 fingerprint of the Q10
#   Q10_APP        default the installed RetroArch app id
set -eu

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
MRP_DIR=$(CDPATH= cd -- "$SCRIPT_DIR/.." && pwd)
BB10_DIR=$(CDPATH= cd -- "$MRP_DIR/.." && pwd)

Q10_HOST=${Q10_HOST:-100.74.248.99}
Q10_KEY=${Q10_KEY:-$BB10_DIR/q10-root/keys/id_rsa.ppk}
Q10_HOSTKEY=${Q10_HOSTKEY:-SHA256:OiFtjdurVikFuGGihdplNqdJhjxvKFQSNNigSVB0szU}
Q10_APP=${Q10_APP:-com.emulator.RetroArch.gYABgGbiAsHyL2aFoZigjT1w8pA}

APP_DIR="/apps/$Q10_APP"
DATA_DIR="/accounts/1000/appdata/$Q10_APP/data"
CORE_LOCAL="$MRP_DIR/dist/nano-j2me/nano_j2me_libretro_qnx-profile.so"
CORE_REMOTE="$APP_DIR/native/lib/nano_j2me_libretro_qnx.so"

plink_do()
{
	timeout 60 plink -ssh -batch -hostkey "$Q10_HOSTKEY" -i "$Q10_KEY" \
		"root@$Q10_HOST" "$@"
}

pscp_do()
{
	pscp -batch -hostkey "$Q10_HOSTKEY" -i "$Q10_KEY" "$@"
}

cmd_install()
{
	[ -f "$CORE_LOCAL" ] || {
		echo "missing $CORE_LOCAL; run PROFILE_TIMING=1 tools/build_nano_j2me.sh" >&2
		exit 1
	}
	plink_do "test -f $CORE_REMOTE.bak-normal || cp $CORE_REMOTE $CORE_REMOTE.bak-normal"
	pscp_do "$CORE_LOCAL" "root@$Q10_HOST:$CORE_REMOTE.profile-new"
	plink_do "chmod 775 $CORE_REMOTE.profile-new && \
	          chown apps:dev0 $CORE_REMOTE.profile-new && \
	          mv -f $CORE_REMOTE.profile-new $CORE_REMOTE && \
	          cksum $CORE_REMOTE"
	cksum "$CORE_LOCAL"
	echo "installed; fully close and reopen RetroArch before testing"
}

cmd_normal()
{
	plink_do "test -f $CORE_REMOTE.bak-normal || { echo 'no backup' >&2; exit 1; }"
	pscp_do "root@$Q10_HOST:$CORE_REMOTE.bak-normal" "$CORE_REMOTE.normal-new"
	plink_do "chmod 775 $CORE_REMOTE.normal-new && \
	          chown apps:dev0 $CORE_REMOTE.normal-new && \
	          mv -f $CORE_REMOTE.normal-new $CORE_REMOTE && \
	          cksum $CORE_REMOTE"
}

cmd_pull()
{
	out=${1:-$MRP_DIR/dist/nano_j2me_profile.log}
	plink_do "find $DATA_DIR -name nano_j2me_profile.log 2>/dev/null | head -n 1" > /tmp/nano_profile_remote_path.$$ 2>/dev/null || true
	remote=$(tr -d '\r' < /tmp/nano_profile_remote_path.$$ | head -n 1)
	rm -f /tmp/nano_profile_remote_path.$$
	if [ -z "$remote" ]; then
		echo "no nano_j2me_profile.log under $DATA_DIR" >&2
		echo "the profiling core may not be installed, or the app has not run yet" >&2
		exit 1
	fi
	pscp_do "root@$Q10_HOST:$remote" "$out"
	echo "pulled $remote -> $out"
}

cmd_slog()
{
	plink_do "slog2info -b retroarch 2>/dev/null | grep -a 'nano_j2me' | tail -n 80"
}

case ${1:-} in
install) cmd_install ;;
normal)  cmd_normal ;;
pull)    shift; cmd_pull "$@" ;;
slog)    cmd_slog ;;
*)
	echo "usage: $0 install|normal|pull [local-file]|slog" >&2
	exit 2
	;;
esac
