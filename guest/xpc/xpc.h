#ifndef BX_GUEST_XPC_H
#define BX_GUEST_XPC_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <dispatch/dispatch.h>

#ifdef __cplusplus
extern "C" {
#endif
typedef const struct bx_xpc_type *xpc_type_t;
typedef struct bx_xpc *xpc_object_t;
typedef xpc_object_t xpc_connection_t, xpc_endpoint_t;
typedef void (^xpc_handler_t)(xpc_object_t);
typedef bool (^xpc_dictionary_applier_t)(const char *, xpc_object_t);
extern const struct bx_xpc_type _xpc_type_connection, _xpc_type_error, _xpc_type_dictionary, _xpc_type_endpoint;
extern const struct bx_xpc_type _xpc_type_string, _xpc_type_data, _xpc_type_int64, _xpc_type_uint64, _xpc_type_bool;
extern struct bx_xpc _xpc_error_connection_invalid, _xpc_error_connection_interrupted;
#define XPC_TYPE_CONNECTION (&_xpc_type_connection)
#define XPC_TYPE_ENDPOINT (&_xpc_type_endpoint)
#define XPC_TYPE_ERROR (&_xpc_type_error)
#define XPC_TYPE_DICTIONARY (&_xpc_type_dictionary)
#define XPC_TYPE_STRING (&_xpc_type_string)
#define XPC_TYPE_DATA (&_xpc_type_data)
#define XPC_TYPE_INT64 (&_xpc_type_int64)
#define XPC_TYPE_UINT64 (&_xpc_type_uint64)
#define XPC_TYPE_BOOL (&_xpc_type_bool)
#define XPC_ERROR_CONNECTION_INVALID (&_xpc_error_connection_invalid)
#define XPC_ERROR_CONNECTION_INTERRUPTED (&_xpc_error_connection_interrupted)
xpc_type_t xpc_get_type(xpc_object_t);
const char *xpc_type_get_name(xpc_type_t);
xpc_object_t xpc_retain(xpc_object_t);
void xpc_release(xpc_object_t);

xpc_object_t xpc_int64_create(int64_t);
int64_t xpc_int64_get_value(xpc_object_t);
xpc_object_t xpc_uint64_create(uint64_t);
uint64_t xpc_uint64_get_value(xpc_object_t);
xpc_object_t xpc_bool_create(bool);
bool xpc_bool_get_value(xpc_object_t);
xpc_object_t xpc_string_create(const char *);
const char *xpc_string_get_string_ptr(xpc_object_t);
size_t xpc_string_get_length(xpc_object_t);
xpc_object_t xpc_data_create(const void *, size_t);
const void *xpc_data_get_bytes_ptr(xpc_object_t);
size_t xpc_data_get_length(xpc_object_t);
xpc_object_t xpc_dictionary_create(const char *const *, const xpc_object_t *, size_t);
xpc_object_t xpc_dictionary_create_empty(void);
xpc_object_t xpc_dictionary_create_reply(xpc_object_t);
size_t xpc_dictionary_get_count(xpc_object_t);
bool xpc_dictionary_apply(xpc_object_t, xpc_dictionary_applier_t);
xpc_object_t xpc_dictionary_get_value(xpc_object_t, const char *);
void xpc_dictionary_set_value(xpc_object_t, const char *, xpc_object_t);
int64_t xpc_dictionary_get_int64(xpc_object_t, const char *);
void xpc_dictionary_set_int64(xpc_object_t, const char *, int64_t);
uint64_t xpc_dictionary_get_uint64(xpc_object_t, const char *);
void xpc_dictionary_set_uint64(xpc_object_t, const char *, uint64_t);
bool xpc_dictionary_get_bool(xpc_object_t, const char *);
void xpc_dictionary_set_bool(xpc_object_t, const char *, bool);
const char *xpc_dictionary_get_string(xpc_object_t, const char *);
void xpc_dictionary_set_string(xpc_object_t, const char *, const char *);
const void *xpc_dictionary_get_data(xpc_object_t, const char *, size_t *);
void xpc_dictionary_set_data(xpc_object_t, const char *, const void *, size_t);

xpc_connection_t xpc_connection_create(const char *, dispatch_queue_t);
xpc_endpoint_t xpc_endpoint_create(xpc_connection_t);
xpc_connection_t xpc_connection_create_from_endpoint(xpc_endpoint_t);
uint32_t xpc_endpoint_copy_listener_port_4sim(xpc_endpoint_t);
xpc_endpoint_t xpc_endpoint_create_mach_port_4sim(uint32_t);
void xpc_connection_set_target_queue(xpc_connection_t, dispatch_queue_t);
void xpc_connection_set_event_handler(xpc_connection_t, xpc_handler_t);
void xpc_connection_resume(xpc_connection_t);
void xpc_connection_activate(xpc_connection_t);
void xpc_connection_cancel(xpc_connection_t);
void xpc_connection_send_message(xpc_connection_t, xpc_object_t);
xpc_object_t xpc_connection_send_message_with_reply_sync(xpc_connection_t, xpc_object_t);
void xpc_connection_send_message_with_reply(xpc_connection_t, xpc_object_t, dispatch_queue_t, xpc_handler_t);
#ifdef __cplusplus
}
#endif
#endif
