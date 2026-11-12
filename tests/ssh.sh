#!/bin/sh
# Gibux: Alpine's dropbear; the host logs in over a port forward.
mkdir -p /etc/dropbear /root/.ssh
chmod 700 /root/.ssh
cp /authorized_keys /root/.ssh/authorized_keys
chmod 600 /root/.ssh/authorized_keys
dropbear -R -F -E -p 22 > /tmp/dropbear.log 2>&1 &
echo "SSHD-STARTED"
# the host ends the run with `poweroff` over ssh; give up after a while
sleep 120
echo SSH-TIMEOUT
cat /tmp/dropbear.log
