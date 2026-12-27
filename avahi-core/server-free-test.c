#ifdef HAVE_CONFIG_H
#include <config.h>
#endif

#include <stdio.h>
#include <stdlib.h>

#include <avahi-common/error.h>
#include <avahi-common/simple-watch.h>
#include <avahi-core/core.h>

static void server_callback(AVAHI_GCC_UNUSED AvahiServer *s, AvahiServerState state, void *userdata) {
    int *running = userdata;

    if (state == AVAHI_SERVER_RUNNING)
        *running = 1;
}

int main(void) {
    AvahiServerConfig config;
    AvahiSimplePoll *poll;
    AvahiServer *server;
    int error, registering, running = 0;

    if (!(poll = avahi_simple_poll_new()))
        return EXIT_FAILURE;

    /* A single unique host record needs probing on an active interface. */
    avahi_server_config_init(&config);
    config.publish_hinfo = 1;
    config.publish_addresses = 0;
    config.publish_domain = 0;
    server = avahi_server_new(avahi_simple_poll_get(poll), &config, server_callback, &running, &error);
    avahi_server_config_free(&config);

    if (!server) {
        fprintf(stderr, "avahi_server_new: %s\n", avahi_strerror(error));
        avahi_simple_poll_free(poll);
        return error == AVAHI_ERR_NO_NETWORK ? 77 : EXIT_FAILURE;
    }

    /* Free the server before dispatching any probe timers. */
    registering = avahi_server_get_state(server) == AVAHI_SERVER_REGISTERING;
    running = 0;
    avahi_server_free(server);
    avahi_simple_poll_free(poll);

    if (!registering) {
        fprintf(stderr, "No host probe pending on this system\n");
        return 77;
    }
    if (running) {
        fprintf(stderr, "Unexpected RUNNING callback during avahi_server_free()\n");
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}
