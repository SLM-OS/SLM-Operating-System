/*
 * Named skip reasons for the live network tests (#1347).
 *
 * A live network test skips only with a reason that names why. When
 * the network is not up, the reason points at test_net_init_live, which
 * runs first and either fails by name (a NIC driver whose init failed)
 * or prints its own named skip (no NIC driver; NIC present but no link).
 * Never "network not initialized".
 */
#ifndef TEST_NET_SKIP_H
#define TEST_NET_SKIP_H

#define NET_NOT_UP_SKIP "network not up: see test_net_init_live"

#endif /* TEST_NET_SKIP_H */
