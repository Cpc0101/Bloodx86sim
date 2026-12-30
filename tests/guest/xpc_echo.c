#include "guest.h"
#include <xpc/xpc.h>
#define CHECK(e) do { if (!(e)) return __LINE__; } while (0)
static dispatch_time_t limit(void) { return dispatch_time(0, 3000000000ll); }

int main(void) {
    dispatch_queue_t queue = dispatch_queue_create("test.echo", NULL);
    dispatch_semaphore_t async = dispatch_semaphore_create(0), dead = dispatch_semaphore_create(0);
    CHECK(!xpc_connection_create("unregistered", queue));
    xpc_connection_t listener = xpc_connection_create(NULL, queue);
    CHECK(listener);
    __block unsigned requests = 0, peers = 0, errors = 0;
    xpc_connection_set_event_handler(listener, ^(xpc_object_t peer) {
        if (xpc_get_type(peer) != XPC_TYPE_CONNECTION) { ++errors; return; }
        ++peers;
        xpc_connection_set_event_handler(peer, ^(xpc_object_t msg) {
            if (msg == XPC_ERROR_CONNECTION_INVALID) {
                dispatch_semaphore_signal(dead);
                return;
            }
            ++requests;
            xpc_object_t reply = xpc_dictionary_create_reply(msg);
            if (!reply) { ++errors; return; }
            size_t length = 0;
            const void *data = xpc_dictionary_get_data(msg, "payload", &length);
            if (xpc_dictionary_get_count(msg) != 5 ||
                strcmp(xpc_dictionary_get_string(msg, "name"), "模拟器") ||
                length != 3 || !data || memcmp(data, "a\0c", 3) ||
                !xpc_dictionary_get_bool(msg, "present") ||
                xpc_dictionary_get_uint64(msg, "unsigned") != UINT64_MAX ||
                xpc_dictionary_get_int64(msg, "unsigned")) ++errors;
            xpc_dictionary_set_int64(reply, "answer", 1 + xpc_dictionary_get_int64(msg, "number"));
            xpc_dictionary_set_string(reply, "echo", xpc_dictionary_get_string(msg, "name"));
            xpc_connection_send_message(peer, reply);
            xpc_release(reply);
        });
        xpc_connection_activate(peer);
    });
    xpc_connection_resume(listener);
    xpc_endpoint_t endpoint = xpc_endpoint_create(listener);
    CHECK(endpoint && xpc_get_type(endpoint) == XPC_TYPE_ENDPOINT);
    xpc_connection_t client = xpc_connection_create_from_endpoint(endpoint);
    CHECK(client && !xpc_endpoint_create(client));
    xpc_release(endpoint);
    xpc_connection_resume(client);

    xpc_object_t msg = xpc_dictionary_create_empty();
    xpc_dictionary_set_string(msg, "name", "模拟器");
    xpc_dictionary_set_bool(msg, "present", true);
    xpc_dictionary_set_data(msg, "payload", "a\0c", 3);
    xpc_dictionary_set_uint64(msg, "unsigned", UINT64_MAX);
    xpc_dictionary_set_uint64(msg, "obsolete", 7);
    xpc_dictionary_set_value(msg, "obsolete", NULL);
    for (int i = -12; i < 12; ++i) {
        xpc_dictionary_set_int64(msg, "number", i);
        xpc_object_t r = xpc_connection_send_message_with_reply_sync(client, msg);
        CHECK(xpc_get_type(r) == XPC_TYPE_DICTIONARY && !xpc_dictionary_create_reply(r));
        CHECK(xpc_dictionary_get_int64(r, "answer") == i + 1);
        CHECK(!strcmp(xpc_dictionary_get_string(r, "echo"), "模拟器"));
        xpc_release(r);
    }
    xpc_connection_send_message_with_reply(client, msg, queue, ^(xpc_object_t r) {
        if (xpc_dictionary_get_int64(r, "answer") != 12) ++errors;
        dispatch_semaphore_signal(async);
    });
    xpc_release(msg);
    CHECK(!dispatch_semaphore_wait(async, limit()));
    CHECK(requests == 25 && peers == 1 && !errors);
    xpc_connection_cancel(client);
    CHECK(!dispatch_semaphore_wait(dead, limit()));
    xpc_release(client);
    xpc_release(listener);
    dispatch_release(queue);
    dispatch_release(async);
    dispatch_release(dead);
    return 0;
}
