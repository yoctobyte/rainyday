#!/bin/ash
# Rainyday networking: loopback, a download from the host, a server the host dials.
ifconfig lo up                  # lo starts down, as on Linux
/bin/nettest loop
/bin/nettest unix
/bin/nettest icmperr
/bin/nettest get 10.0.2.2 18766 /pascal26
/bin/nettest serve 8080
echo NET-DONE
