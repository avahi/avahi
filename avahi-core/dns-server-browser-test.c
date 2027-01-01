/***
  This file is part of avahi.

  avahi is free software; you can redistribute it and/or modify it
  under the terms of the GNU Lesser General Public License as
  published by the Free Software Foundation; either version 2.1 of the
  License, or (at your option) any later version.

  avahi is distributed in the hope that it will be useful, but WITHOUT
  ANY WARRANTY; without even the implied warranty of MERCHANTABILITY
  or FITNESS FOR A PARTICULAR PURPOSE. See the GNU Lesser General
  Public License for more details.

  You should have received a copy of the GNU Lesser General Public
  License along with avahi; if not, write to the Free Software
  Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA 02111-1307
  USA.
***/

#ifdef HAVE_CONFIG_H
#include <config.h>
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <avahi-common/address.h>
#include <avahi-common/error.h>
#include <avahi-common/malloc.h>
#include <avahi-common/simple-watch.h>
#include <avahi-common/timeval.h>

#include <avahi-core/cache.h>
#include <avahi-core/core.h>
#include <avahi-core/dns-srv-rr.h>
#include <avahi-core/lookup.h>
#include <avahi-core/rr.h>

#include "internal.h"

static AvahiServer *server = NULL;
static int n_new = 0;
static int n_remove = 0;
static int failed = 0;

static void quit_timeout_callback(AVAHI_GCC_UNUSED AvahiTimeout *timeout, void *userdata) {
    avahi_simple_poll_quit(userdata);
}

static void check_address(const AvahiAddress *a) {
    char t[AVAHI_ADDRESS_STR_MAX];

    if (!a) {
        fprintf(stderr, "callback got a NULL address\n");
        failed = 1;
        return;
    }

    if (a->proto != AVAHI_PROTO_INET && a->proto != AVAHI_PROTO_INET6) {
        fprintf(stderr, "callback got an invalid address protocol %d\n", a->proto);
        failed = 1;
        return;
    }

    if (!avahi_address_snprint(t, sizeof(t), a)) {
        fprintf(stderr, "failed to format callback address\n");
        failed = 1;
    }
}

static void dsb_callback(
    AVAHI_GCC_UNUSED AvahiSDNSServerBrowser *b,
    AVAHI_GCC_UNUSED AvahiIfIndex interface,
    AVAHI_GCC_UNUSED AvahiProtocol protocol,
    AvahiBrowserEvent event,
    const char *host_name,
    const AvahiAddress *a,
    AVAHI_GCC_UNUSED uint16_t port,
    AVAHI_GCC_UNUSED AvahiLookupResultFlags flags,
    AVAHI_GCC_UNUSED void *userdata) {

    switch (event) {
        case AVAHI_BROWSER_NEW:
            if (!host_name || strcmp(host_name, "dns.local")) {
                fprintf(stderr, "unexpected NEW host %s\n", host_name ? host_name : "(null)");
                failed = 1;
                return;
            }
            check_address(a);
            n_new++;
            break;

        case AVAHI_BROWSER_REMOVE:
            check_address(a);
            n_remove++;
            break;

        case AVAHI_BROWSER_FAILURE:
        case AVAHI_BROWSER_ALL_FOR_NOW:
        case AVAHI_BROWSER_CACHE_EXHAUSTED:
            break;
    }
}

static AvahiCache *first_cache(void) {
    if (!server || !server->monitor || !server->monitor->interfaces) {
        fprintf(stderr, "no mDNS interface available\n");
        exit(EXIT_FAILURE);
    }

    return server->monitor->interfaces->cache;
}

static void add_a(const char *name, const char *addr) {
    AvahiRecord *record;
    AvahiAddress src, parsed;

    avahi_address_parse("192.0.2.1", AVAHI_PROTO_INET, &src);
    avahi_address_parse(addr, AVAHI_PROTO_INET, &parsed);

    record = avahi_record_new_full(name, AVAHI_DNS_CLASS_IN, AVAHI_DNS_TYPE_A, 120);
    record->data.a.address = parsed.data.ipv4;
    avahi_cache_update(first_cache(), record, 0, &src);
    avahi_record_unref(record);
}

static void add_srv(const char *name, const char *target, uint32_t ttl) {
    AvahiRecord *record;
    AvahiAddress src;

    avahi_address_parse("192.0.2.1", AVAHI_PROTO_INET, &src);

    record = avahi_record_new_full(name, AVAHI_DNS_CLASS_IN, AVAHI_DNS_TYPE_SRV, ttl);
    record->data.srv.priority = 0;
    record->data.srv.weight = 0;
    record->data.srv.port = 53;
    record->data.srv.name = avahi_strdup(target);
    avahi_cache_update(first_cache(), record, ttl == 0, &src);
    avahi_record_unref(record);
}

static void inject_unresolved(AVAHI_GCC_UNUSED AvahiTimeout *timeout, AVAHI_GCC_UNUSED void *userdata) {
    /* Single-label targets cannot be resolved, so NEW must not fire. */
    add_srv("_domain._udp.local", "foo", 120);
}

static void withdraw_unresolved(AVAHI_GCC_UNUSED AvahiTimeout *timeout, AVAHI_GCC_UNUSED void *userdata) {
    add_srv("_domain._udp.local", "foo", 0);
}

static void inject_resolved(AVAHI_GCC_UNUSED AvahiTimeout *timeout, AVAHI_GCC_UNUSED void *userdata) {
    add_a("dns.local", "192.0.2.53");
    add_srv("_domain._udp.local", "dns.local", 120);
}

static void withdraw_resolved(AVAHI_GCC_UNUSED AvahiTimeout *timeout, AVAHI_GCC_UNUSED void *userdata) {
    add_srv("_domain._udp.local", "dns.local", 0);
}

static void check_unresolved_done(AVAHI_GCC_UNUSED AvahiTimeout *timeout, void *userdata) {
    if (n_new != 0 || n_remove != 0) {
        fprintf(stderr, "unresolved DNS server produced NEW=%d REMOVE=%d\n", n_new, n_remove);
        failed = 1;
    }

    avahi_simple_poll_quit(userdata);
}

static void check_resolved_done(AVAHI_GCC_UNUSED AvahiTimeout *timeout, void *userdata) {
    if (n_new < 1 || n_remove < 1) {
        fprintf(stderr, "resolved DNS server produced NEW=%d REMOVE=%d\n", n_new, n_remove);
        failed = 1;
    }

    avahi_simple_poll_quit(userdata);
}

static void server_callback(AVAHI_GCC_UNUSED AvahiServer *s, AvahiServerState state, AVAHI_GCC_UNUSED void *userdata) {
    if (state == AVAHI_SERVER_FAILURE) {
        fprintf(stderr, "server failure: %s\n", avahi_strerror(avahi_server_errno(s)));
        failed = 1;
    }
}

static int run_case(int resolved) {
    int error;
    AvahiServerConfig config;
    AvahiSimplePoll *simple_poll;
    AvahiSDNSServerBrowser *browser;
    const AvahiPoll *poll_api;
    struct timeval tv;

    n_new = 0;
    n_remove = 0;

    simple_poll = avahi_simple_poll_new();
    poll_api = avahi_simple_poll_get(simple_poll);

    avahi_server_config_init(&config);
    config.use_ipv6 = 0;
    config.publish_hinfo = 0;
    config.publish_addresses = 0;
    config.publish_workstation = 0;
    config.publish_domain = 0;
    server = avahi_server_new(poll_api, &config, server_callback, NULL, &error);
    avahi_server_config_free(&config);

    if (!server) {
        fprintf(stderr, "avahi_server_new failed: %s\n", avahi_strerror(error));
        avahi_simple_poll_free(simple_poll);
        return -1;
    }

    browser = avahi_s_dns_server_browser_new(
        server,
        AVAHI_IF_UNSPEC,
        AVAHI_PROTO_UNSPEC,
        "local",
        AVAHI_DNS_SERVER_RESOLVE,
        AVAHI_PROTO_UNSPEC,
        AVAHI_LOOKUP_USE_MULTICAST,
        dsb_callback,
        NULL);

    if (!browser) {
        fprintf(stderr, "dns server browser failed: %s\n", avahi_strerror(avahi_server_errno(server)));
        avahi_server_free(server);
        avahi_simple_poll_free(simple_poll);
        return -1;
    }

    if (resolved) {
        avahi_elapse_time(&tv, 200, 0);
        poll_api->timeout_new(poll_api, &tv, inject_resolved, browser);
        avahi_elapse_time(&tv, 800, 0);
        poll_api->timeout_new(poll_api, &tv, withdraw_resolved, browser);
        avahi_elapse_time(&tv, 2500, 0);
        poll_api->timeout_new(poll_api, &tv, check_resolved_done, simple_poll);
    } else {
        avahi_elapse_time(&tv, 200, 0);
        poll_api->timeout_new(poll_api, &tv, inject_unresolved, browser);
        avahi_elapse_time(&tv, 800, 0);
        poll_api->timeout_new(poll_api, &tv, withdraw_unresolved, browser);
        avahi_elapse_time(&tv, 2500, 0);
        poll_api->timeout_new(poll_api, &tv, check_unresolved_done, simple_poll);
    }

    avahi_elapse_time(&tv, 5000, 0);
    poll_api->timeout_new(poll_api, &tv, quit_timeout_callback, simple_poll);

    avahi_simple_poll_loop(simple_poll);

    avahi_s_dns_server_browser_free(browser);
    avahi_server_free(server);
    avahi_simple_poll_free(simple_poll);
    server = NULL;

    return failed ? -1 : 0;
}

int main(AVAHI_GCC_UNUSED int argc, AVAHI_GCC_UNUSED char *argv[]) {
    if (run_case(0) < 0)
        return EXIT_FAILURE;

    if (run_case(1) < 0)
        return EXIT_FAILURE;

    return EXIT_SUCCESS;
}
