# SPDX-License-Identifier: GPL-2.0-only
"""OS4 vendor module startup after firmware mounts."""
import hashlib

IPA = 'ipa_fmwk gsim ipam rmnet_ctl rmnet_core rndisipam ipa_clientsm ipanetm'.split()
MEDIA = 'qcom_ipc_lite synx-driver cameralog msm-mmrm camera msm-eva msm_video'.split()
WAIT = b'    wait_for_prop vendor.all.modules.ready 1\n'
START = b'    start vendor.modprobe\n'
EXEC = b'    exec_start vendor.modprobe\n'
SERVICE = b'service vendor.modprobe /vendor/bin/vendor_modprobe.sh\n'


def kernel_rc(rc):
    if (rc.count(SERVICE) != 1 or rc.count(WAIT) != 1 or
            b'on post-fs\n' + WAIT not in rc or rc.count(START) != 1 or
            EXEC in rc or START not in rc.partition(b'on early-init\n')[2].split(b'\non ', 1)[0]):
        raise ValueError('Unexpected vendor.modprobe barrier')
    stanza = rc.split(SERVICE)[1].split(b'\n\n')[0].splitlines()
    if (b'    oneshot' not in stanza or b'    disabled' not in stanza or
            any(b'timeout_period' in line for line in stanza)):
        raise ValueError('Unexpected vendor.modprobe lifetime')
    # A failed start may never publish init.svc.vendor.modprobe=stopped.
    # Let init track the oneshot directly, after fs has mounted firmware.
    return rc.replace(START, b'').replace(WAIT, EXEC).replace(
        SERVICE, SERVICE + b'    timeout_period 45\n')


def loader(script):
    # Replace only the pinned, bundled serial loader. Preserve other ROM inputs.
    if hashlib.sha256(script.encode()).hexdigest() != (
            '506f9ea2ffd6d4ff1a3af50a228bff7b6ee1498bcf8eba47f035b4c3a1f1a5f0'):
        raise ValueError('Unexpected Vermeer vendor module script')
    return '''#!/vendor/bin/sh
# Switching from charger to late-init can run the same oneshot again.
[ "$(getprop vendor.all.modules.ready)" = 1 ] && exit 0
root=/second_stage_resources/vermeer-fstab/mnt
load_chain() {
  dir=$1
  shift
  for name in "$@"; do
    echo "VERMEER MODPROBE: begin $name"
    /vendor/bin/insmod "$root/$dir/$name.ko"
    rc=$?
    echo "VERMEER MODPROBE: end $name status=$rc"
    if [ "$rc" -ne 0 ] && [ "$dir" = ipa_modules ]; then
      return "$rc"
    fi
  done
  return 0
}
# Allow a short delay for firmware visibility after mount_all.
tries=0
while [ ! -e /vendor/firmware_mnt/image/ipa_fws.mdt ]; do
  if [ "$tries" -ge 200 ]; then
    echo "VERMEER MODPROBE: IPA firmware timeout" >&2
    exit 1
  fi
  sleep 0.1 || exit 1
  tries=$((tries + 1))
done
load_chain ipa_modules %s
ipa_rc=$?
load_chain camera_modules %s
[ "$ipa_rc" -eq 0 ] || exit "$ipa_rc"
setprop vendor.all.modules.ready 1
''' % (' '.join(IPA), ' '.join(MEDIA))
