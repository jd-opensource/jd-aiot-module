#ifndef __XIOT_PROTOCOL_H__
#define __XIOT_PROTOCOL_H__

#include <stdint.h>
#include <stdbool.h>

#include "cJSON.h"

#ifdef __cplusplus
extern "C" {
#endif

#define XIOT_PROTOCOL_MAX_MESSAGE_SIZE              (4096)
#define XIOT_PROTOCOL_MAX_JSON_DEPTH                (16)
#define XIOT_PROTOCOL_MAX_COLLECTION_ITEMS          (128)

/**
 * @brief  XIOT property value types
 */
typedef enum {
    XIOT_PROPERTY_TYPE_UNKNOWN     = 0,     /*!< Unknown value type */
    XIOT_PROPERTY_TYPE_BOOL        = 1,     /*!< Boolean value */
    XIOT_PROPERTY_TYPE_UINT8       = 2,     /*!< Unsigned 8-bit integer value */
    XIOT_PROPERTY_TYPE_UINT16      = 3,     /*!< Unsigned 16-bit integer value */
    XIOT_PROPERTY_TYPE_UINT32      = 4,     /*!< Unsigned 32-bit integer value */
    XIOT_PROPERTY_TYPE_INT8        = 5,     /*!< Signed 8-bit integer value */
    XIOT_PROPERTY_TYPE_INT16       = 6,     /*!< Signed 16-bit integer value */
    XIOT_PROPERTY_TYPE_INT32       = 7,     /*!< Signed 32-bit integer value */
    XIOT_PROPERTY_TYPE_INT64       = 8,     /*!< Signed 64-bit integer value */
    XIOT_PROPERTY_TYPE_FLOAT       = 9,     /*!< Floating-point value */
    XIOT_PROPERTY_TYPE_STRING      = 10,    /*!< Null-terminated UTF-8 string value */
    XIOT_PROPERTY_TYPE_COMBINATION = 11,    /*!< Nested property collection */
    XIOT_PROPERTY_TYPE_NUMBER      = 12,    /*!< Generic JSON number value */
    XIOT_PROPERTY_TYPE_MAX         = 13,    /*!< Property type count */
} xiot_property_type_t;

/**
 * @brief  XIOT property identifier
 */
typedef struct {
    const char  *did;   /*!< Device identifier; caller owns the string */
    uint16_t     siid;  /*!< Service instance identifier */
    uint16_t     piid;  /*!< Property instance identifier */
} xiot_prop_info_t;

struct xiot_props_s;

/**
 * @brief  XIOT property value
 *
 *         The active union member is selected by @c type. Strings and nested properties
 *         returned by xiot_cloud_msg_parse() are owned by the parsed message.
 */
typedef struct {
    int  type;  /*!< Active xiot_property_type_t value */
    union {
        uint32_t             u;    /*!< Unsigned integer or Boolean value */
        int32_t              i;    /*!< Signed integer value */
        int64_t              i64;  /*!< Signed 64-bit integer value */
        double               f;    /*!< Floating-point or generic number value */
        char                *s;    /*!< Null-terminated string value */
        struct xiot_props_s *p;    /*!< Nested property collection */
    };
} xiot_prop_val_t;

/**
 * @brief  Collection of XIOT properties
 */
typedef struct xiot_props_s {
    xiot_prop_info_t  *infos;     /*!< Property identifiers */
    xiot_prop_val_t   *vals;      /*!< Property values parallel to @c infos */
    int                prop_cnt;  /*!< Number of valid entries */
} xiot_props_t;

/**
 * @brief  XIOT device summary
 */
typedef struct {
    const char  *did;              /*!< Device identifier */
    const char  *dev_type;         /*!< Device type; NULL selects product fields */
    int          pid;              /*!< Product identifier */
    int          feature_version;  /*!< Product feature version */
    const char  *parentId;         /*!< Parent device identifier */
    const char  *protocol;         /*!< Device protocol name */
    int          online;           /*!< Nonzero when the device is online */
} xiot_dev_summary_t;

/**
 * @brief  XIOT property argument
 */
typedef struct {
    xiot_prop_info_t    info;     /*!< Property identifier */
    xiot_prop_val_t    *vals;     /*!< Argument values */
    int                 val_cnt;  /*!< Number of valid values */
} xiot_prop_arg_t;

/**
 * @brief  XIOT action identifier
 */
typedef struct {
    const char  *did;   /*!< Device identifier */
    uint16_t     siid;  /*!< Service instance identifier */
    uint16_t     aiid;  /*!< Action instance identifier */
} xiot_action_info_t;

/**
 * @brief  XIOT action and its arguments
 */
typedef struct {
    xiot_action_info_t   info;     /*!< Action identifier */
    xiot_prop_arg_t     *args;     /*!< Action arguments */
    int                  arg_cnt;  /*!< Number of valid arguments */
} xiot_action_t;

/**
 * @brief  XIOT action result
 */
typedef struct {
    xiot_action_t  action;       /*!< Action identifier and output arguments */
    int            status;       /*!< Protocol status code */
    const char    *description;  /*!< Optional status description */
} xiot_action_result_t;

/**
 * @brief  XIOT property operation result
 */
typedef struct {
    int              status;       /*!< Protocol status code */
    const char      *description;  /*!< Optional status description */
    xiot_prop_val_t  val;          /*!< Property value when status is zero */
} xiot_prop_result_t;

/**
 * @brief  XIOT cloud message types
 */
typedef enum {
    XIOT_MSG_TYPE_ERROR                        = 0,  /*!< Unknown or unsupported message */
    XIOT_MSG_TYPE_IQ_QUERY_WRITE_PROP          = 1,  /*!< Property write query */
    XIOT_MSG_TYPE_IQ_QUERY_READ_PROP           = 2,  /*!< Property read query */
    XIOT_MSG_TYPE_IQ_QUERY_INVOKE_ACTIONS      = 3,  /*!< Action invocation query */
    XIOT_MSG_TYPE_IQ_QUERY_READ_CHILDS       = 4,  /*!< Child device query */
    XIOT_MSG_TYPE_IQ_QUERY_PING                = 5,  /*!< Ping query */
    XIOT_MSG_TYPE_IQ_QUERY_BYEBYE              = 6,  /*!< Disconnect query */
    XIOT_MSG_TYPE_IQ_RESULT_BYEBYE             = 7,  /*!< Disconnect result */
    XIOT_MSG_TYPE_IQ_RESULT_PING               = 8,  /*!< Ping result */
    XIOT_MSG_TYPE_IQ_RESULT_GET_ACCESS_KEY     = 9,  /*!< Access-key query result */
    XIOT_MSG_TYPE_IQ_RESULT_SET_ACCESS_KEY     = 10, /*!< Access-key update result */
    XIOT_MSG_TYPE_MESSAGE_CHILDREN_ADDED       = 11, /*!< Child devices added message */
    XIOT_MSG_TYPE_MESSAGE_CHILDREN_REMOVED     = 12, /*!< Child devices removed message */
    XIOT_MSG_TYPE_MESSAGE_PROPERTIES_CHANGED   = 13, /*!< Properties changed message */
    XIOT_MSG_TYPE_MESSAGE_EVENT_OCCURRED       = 14, /*!< Event occurred message */
    XIOT_MSG_TYPE_MESSAGE_SUMMARY_CHANGED      = 15, /*!< Device summary changed message */
    XIOT_MSG_TYPE_MESSAGE_DEV_BIND             = 16, /*!< Device ownership taken message */
    XIOT_MSG_TYPE_MESSAGE_DEV_UNBIND           = 17, /*!< Device ownership disclaimed message */
    XIOT_MSG_TYPE_IQ_QUERY_RPC                 = 18, /*!< RPC query */
    XIOT_MSG_TYPE_IQ_QUERY_START_TRANSMISSION  = 19, /*!< Start-transmission query */
    XIOT_MSG_TYPE_IQ_QUERY_TRANSMIT            = 20, /*!< Transmission data query */
    XIOT_MSG_TYPE_IQ_QUERY_STOP_TRANSMISSION   = 21, /*!< Stop-transmission query */
    XIOT_MSG_TYPE_IQ_RESULT_START_TRANSMISSION = 22, /*!< Start-transmission result */
    XIOT_MSG_TYPE_IQ_RESULT_TRANSMIT           = 23, /*!< Transmission data result */
    XIOT_MSG_TYPE_IQ_RESULT_STOP_TRANSMISSION  = 24, /*!< Stop-transmission result */
    XIOT_MSG_TYPE_IQ_QUERY_GET_TIMESTAMP       = 25, /*!< Timestamp query */
    XIOT_MSG_TYPE_IQ_RESULT_GET_TIMESTAMP      = 26, /*!< Timestamp query result */
    XIOT_MSG_TYPE_IQ_ERROR                     = 27, /*!< IQ error response */
    XIOT_MSG_TYPE_MESSAGE_SESSION_CREATED      = 28, /*!< Transmission session created message */
    XIOT_MSG_TYPE_MESSAGE_TRANSMISSION_ERROR   = 29, /*!< Transmission exception message */
    XIOT_MSG_TYPE_MESSAGE_STATUS_CHANGED       = 30, /*!< Status changed */
} xiot_msg_type_t;

/**
 * @brief  Parsed RPC query parameters
 */
typedef struct {
    char    *did;   /*!< Owned device identifier */
    cJSON   *data;  /*!< Owned RPC data object detached from the parsed tree */
} xiot_query_rpc_params_t;

/**
 * @brief  Parsed property write query parameters
 */
typedef struct {
    int                prop_cnt;  /*!< Number of valid properties */
    xiot_prop_info_t  *info;      /*!< Property identifiers */
    xiot_prop_val_t   *vals;      /*!< Property values parallel to @c info */
} xiot_query_write_prop_params_t;

/**
 * @brief  Parsed property read query parameters
 */
typedef struct {
    int                prop_cnt;  /*!< Number of valid properties */
    xiot_prop_info_t  *info;      /*!< Property identifiers */
} xiot_query_read_prop_params_t;

/**
 * @brief  Parsed child-device query parameters
 */
typedef struct {
    char *parent_did;  /*!< Owned parent device identifier */
} xiot_query_child_params_t;

/**
 * @brief  Parsed action invocation parameters
 */
typedef struct {
    xiot_action_t  *actions;     /*!< Parsed actions */
    int             action_cnt;  /*!< Number of valid actions */
} xiot_query_action_params_t;

/**
 * @brief  Parsed access-key query result
 */
typedef struct {
    char *access_key;  /*!< Owned access key */
} xiot_result_get_access_key_t;

/**
 * @brief  Parsed timestamp query result
 */
typedef struct {
    char *receive;   /*!< Owned server receive timestamp */
    char *transmit;  /*!< Owned server transmit timestamp */
} xiot_result_get_timestamp_t;

/**
 * @brief  Parsed transmission notification
 */
typedef struct {
    char *session_id;  /*!< Owned transmission session identifier */
    char *exception;   /*!< Owned exception text; NULL for session-created messages */
} xiot_message_transmission_info_t;

/**
 * @brief  XIOT transmission forwarding header
 */
typedef struct {
    const char *name;   /*!< Header name; caller retains ownership */
    const char *value;  /*!< Header value; caller retains ownership */
} xiot_transmission_header_t;

/**
 * @brief  Parsed device ownership information
 */
typedef struct {
    char *appId;    /*!< Owned application identifier */
    char *ownerId;  /*!< Owned owner identifier */
    char *did;      /*!< Owned device identifier */
} xiot_message_bind_info_t;

/**
 * @brief XIot init status changed information
 * 
 */
 typedef struct {
    bool ready;
 } xiot_message_status_changed_t;

/**
 * @brief  Parsed XIOT cloud message
 *
 *         Instances are created by xiot_cloud_msg_parse() and must be released with
 *         xiot_cloud_msg_free(). All pointers contained by the message remain valid
 *         until the message is released.
 */
typedef struct {
    char  *id;    /*!< Owned message identifier; may be NULL for transmission notifications */
    int    type;  /*!< Parsed xiot_msg_type_t value */
    union {
        xiot_query_write_prop_params_t   write_prop;       /*!< Property write query */
        xiot_query_read_prop_params_t    read_prop;        /*!< Property read query */
        xiot_query_child_params_t        query_child;      /*!< Child-device query */
        xiot_query_action_params_t       action_invoke;    /*!< Action invocation query */
        xiot_result_get_access_key_t     get_key;          /*!< Access-key result */
        xiot_message_bind_info_t         dev_bind_unbind;  /*!< Ownership message */
        xiot_query_rpc_params_t          rpc;              /*!< RPC query */
        xiot_result_get_timestamp_t      get_timestamp;    /*!< Timestamp result */
        xiot_message_transmission_info_t transmission;     /*!< Transmission notification */
        xiot_message_status_changed_t    status_changed;   /*!< Status changed */
    };
} xiot_cloud_msg_t;

/**
 * @brief  Create a device summary-changed message
 *
 * @param[in]  id           Message identifier
 * @param[in]  dev_summary  Device summary to serialize; caller retains ownership
 *
 * @return
 *       - Non-NULL  Newly allocated JSON tree; release with cJSON_Delete()
 *       - NULL      If an argument is invalid or allocation fails
 */
cJSON *xiot_summary_change_message_create(const char *id, const xiot_dev_summary_t *dev_summary);

/**
 * @brief  Create a child-devices-added message
 *
 * @param[in]  id               Message identifier
 * @param[in]  parent_did       Parent device identifier
 * @param[in]  dev_summary      Device summaries; caller retains ownership
 * @param[in]  dev_summary_cnt  Number of entries in @c dev_summary
 *
 * @return
 *       - Non-NULL  Newly allocated JSON tree; release with cJSON_Delete()
 *       - NULL      If an argument is invalid or allocation fails
 */
cJSON *xiot_child_add_message_create(const char *id, const char *parent_did,
                                     const xiot_dev_summary_t dev_summary[], int dev_summary_cnt);

/**
 * @brief  Create a child-devices-removed message
 *
 * @param[in]  id          Message identifier
 * @param[in]  parent_did  Parent device identifier
 * @param[in]  dev_did     Device identifier array; caller retains ownership
 * @param[in]  dev_cnt     Number of entries in @c dev_did
 *
 * @return
 *       - Non-NULL  Newly allocated JSON tree; release with cJSON_Delete()
 *       - NULL      If an argument is invalid or allocation fails
 */
cJSON *xiot_child_remove_message_create(const char *id, const char *parent_did,
                                        const char *const dev_did[], int dev_cnt);

/**
 * @brief  Create an event-occurred message
 *
 * @param[in]  id        Message identifier
 * @param[in]  did       Device identifier
 * @param[in]  siid      Service instance identifier
 * @param[in]  eiid      Event instance identifier
 * @param[in]  args      Event arguments; caller retains ownership
 * @param[in]  args_cnt  Number of entries in @c args
 *
 * @return
 *       - Non-NULL  Newly allocated JSON tree; release with cJSON_Delete()
 *       - NULL      If an argument is invalid, a value type is unsupported, or allocation fails
 */
cJSON *xiot_event_occurred_message_create(const char *id, const char *did, uint16_t siid, uint16_t eiid,
                                          const xiot_prop_arg_t args[], int args_cnt);

/**
 * @brief  Create a properties-changed message
 *
 * @param[in]  id        Message identifier
 * @param[in]  infos     Property identifiers; caller retains ownership
 * @param[in]  vals      Property values parallel to @c infos
 * @param[in]  prop_cnt  Number of properties
 *
 * @return
 *       - Non-NULL  Newly allocated JSON tree; release with cJSON_Delete()
 *       - NULL      If an argument is invalid, a value type is unsupported, or allocation fails
 */
cJSON *xiot_property_change_message_create(const char *id, const xiot_prop_info_t infos[],
                                           const xiot_prop_val_t vals[], int prop_cnt);

/**
 * @brief  Create a properties-notify message
 *
 * @param[in]  id        Message identifier
 * @param[in]  infos     Property identifiers; caller retains ownership
 * @param[in]  vals      Property values parallel to @c infos
 * @param[in]  prop_cnt  Number of properties
 *
 * @return
 *       - Non-NULL  Newly allocated JSON tree; release with cJSON_Delete()
 *       - NULL      If an argument is invalid, a value type is unsupported, or allocation fails
 */
cJSON *xiot_property_notify_message_create(const char *id, const xiot_prop_info_t infos[],
                                           const xiot_prop_val_t vals[], int prop_cnt);

/**
 * @brief  Create an action invocation result IQ
 *
 * @param[in]  id          Message identifier
 * @param[in]  result      Action results; caller retains ownership
 * @param[in]  result_cnt  Number of entries in @c result
 *
 * @return
 *       - Non-NULL  Newly allocated JSON tree; release with cJSON_Delete()
 *       - NULL      If an argument is invalid, a value type is unsupported, or allocation fails
 */
cJSON *xiot_action_result_iq_create(const char *id, const xiot_action_result_t result[], int result_cnt);

/**
 * @brief  Create a property write result IQ
 *
 * @param[in]  id        Message identifier
 * @param[in]  info      Property identifiers; caller retains ownership
 * @param[in]  result    Property results parallel to @c info
 * @param[in]  prop_cnt  Number of properties
 *
 * @return
 *       - Non-NULL  Newly allocated JSON tree; release with cJSON_Delete()
 *       - NULL      If an argument is invalid or allocation fails
 */
cJSON *xiot_property_write_result_iq_create(const char *id, const xiot_prop_info_t info[],
                                            const xiot_prop_result_t result[], int prop_cnt);

/**
 * @brief  Create a property read result IQ
 *
 * @param[in]  id        Message identifier
 * @param[in]  info      Property identifiers; caller retains ownership
 * @param[in]  result    Property results parallel to @c info
 * @param[in]  prop_cnt  Number of properties
 *
 * @return
 *       - Non-NULL  Newly allocated JSON tree; release with cJSON_Delete()
 *       - NULL      If an argument is invalid, a value type is unsupported, or allocation fails
 */
cJSON *xiot_property_read_result_iq_create(const char *id, const xiot_prop_info_t info[],
                                           const xiot_prop_result_t result[], int prop_cnt);

/**
 * @brief  Create a child-device query result IQ
 *
 * @param[in]  id               Message identifier
 * @param[in]  dev_summary      Device summaries; caller retains ownership
 * @param[in]  dev_summary_cnt  Number of entries in @c dev_summary
 *
 * @return
 *       - Non-NULL  Newly allocated JSON tree; release with cJSON_Delete()
 *       - NULL      If an argument is invalid or allocation fails
 */
cJSON *xiot_get_children_result_iq_create(const char *id, const xiot_dev_summary_t dev_summary[],
                                          int dev_summary_cnt);

/**
 * @brief  Create an access-key query IQ
 *
 * @param[in]  id  Message identifier
 *
 * @return
 *       - Non-NULL  Newly allocated JSON tree; release with cJSON_Delete()
 *       - NULL      If @c id is NULL or allocation fails
 */
cJSON *xiot_get_access_key_query_iq_create(const char *id);

/**
 * @brief  Create an access-key update query IQ
 *
 * @param[in]  id   Message identifier
 * @param[in]  key  Access key
 *
 * @return
 *       - Non-NULL  Newly allocated JSON tree; release with cJSON_Delete()
 *       - NULL      If an argument is NULL or allocation fails
 */
cJSON *xiot_set_access_key_query_iq_create(const char *id, const char *key);

/**
 * @brief  Create a timestamp query IQ
 *
 * @param[in]  id         Message identifier
 * @param[in]  timestamp  Originate timestamp string
 *
 * @return
 *       - Non-NULL  Newly allocated JSON tree; release with cJSON_Delete()
 *       - NULL      If an argument is NULL or allocation fails
 */
cJSON *xiot_get_timestamp_query_iq_create(const char *id, const char *timestamp);

/**
 * @brief  Create a start-transmission query IQ
 *
 * @param[in]  id           Message identifier
 * @param[in]  session_id   Transmission session identifier
 * @param[in]  host         WebSocket host of the receiving endpoint
 * @param[in]  path         WebSocket path of the receiving endpoint
 * @param[in]  params       Optional query parameters forwarded to the receiver; NULL or empty omits the field
 * @param[in]  keepalive    Session hold time in seconds after stop, 0-300; 0 uses the server default
 * @param[in]  headers      Optional forwarding headers; NULL when header_cnt is zero
 * @param[in]  header_cnt   Number of entries in @c headers
 *
 * @return
 *       - Non-NULL  Newly allocated JSON tree; release with cJSON_Delete()
 *       - NULL      If an argument is invalid or allocation fails
 */
cJSON *xiot_start_transmission_query_iq_create(const char *id, const char *session_id, const char *host,
                                               const char *path, const char *params, int keepalive,
                                               const xiot_transmission_header_t headers[], int header_cnt);

/**
 * @brief  Create a transmit query IQ carrying session data
 *
 * @param[in]  id          Message identifier
 * @param[in]  session_id  Transmission session identifier
 * @param[in]  data        Payload data forwarded through the session
 *
 * @return
 *       - Non-NULL  Newly allocated JSON tree; release with cJSON_Delete()
 *       - NULL      If an argument is NULL or allocation fails
 */
cJSON *xiot_transmit_query_iq_create(const char *id, const char *session_id, const char *data);

/**
 * @brief  Create a transmit message carrying session data for a child device
 *
 * @param[in]  id          Message identifier
 * @param[in]  did         Device identifier
 * @param[in]  session_id  Transmission session identifier
 * @param[in]  data        Payload data forwarded through the session
 *
 * @return
 *       - Non-NULL  Newly allocated JSON tree; release with cJSON_Delete()
 *       - NULL      If an argument is NULL or allocation fails
 */
cJSON *xiot_transmit_message_create(const char *id, const char *did, const char *session_id, const char *data);

/**
 * @brief  Create a stop-transmission query IQ
 *
 * @param[in]  id          Message identifier
 * @param[in]  session_id  Transmission session identifier
 *
 * @return
 *       - Non-NULL  Newly allocated JSON tree; release with cJSON_Delete()
 *       - NULL      If an argument is NULL or allocation fails
 */
cJSON *xiot_stop_transmission_query_iq_create(const char *id, const char *session_id);

/**
 * @brief  Create a ping query or result IQ
 *
 * @param[in]  id     Message identifier
 * @param[in]  query  Nonzero for a query; zero for a result
 *
 * @return
 *       - Non-NULL  Newly allocated JSON tree; release with cJSON_Delete()
 *       - NULL      If @c id is NULL or allocation fails
 */
cJSON *xiot_ping_iq_create(const char *id, int query);

/**
 * @brief  Create a disconnect query or result IQ
 *
 * @param[in]  id     Message identifier
 * @param[in]  query  Nonzero for a query; zero for a result
 *
 * @return
 *       - Non-NULL  Newly allocated JSON tree; release with cJSON_Delete()
 *       - NULL      If @c id is NULL or allocation fails
 */
cJSON *xiot_byebye_iq_create(const char *id, int query);

/**
 * @brief  Create an RPC result IQ
 *
 * @note  The function deep-copies @c data. The caller retains ownership on both success
 *        and failure.
 *
 * @param[in]  id    Message identifier
 * @param[in]  data  JSON value to copy as RPC result data
 *
 * @return
 *       - Non-NULL  Newly allocated JSON tree; release with cJSON_Delete()
 *       - NULL      If an argument is NULL or allocation fails
 */
cJSON *xiot_rpc_result_iq_create(const char *id, const cJSON *data);

/**
 * @brief  Parse one XIOT cloud message
 *
 * @note  This function may allocate and is not ISR-safe. Calls using independent inputs
 *        are thread-safe unless cJSON allocation hooks are changed concurrently. Input
 *        is limited by XIOT_PROTOCOL_MAX_MESSAGE_SIZE, XIOT_PROTOCOL_MAX_JSON_DEPTH,
 *        and XIOT_PROTOCOL_MAX_COLLECTION_ITEMS.
 *
 * @param[in]  msg  JSON message bytes; one terminating NUL byte is optional
 * @param[in]  len  Number of available bytes, including the optional NUL; must be positive
 *
 * @return
 *       - Non-NULL  Parsed message; release with xiot_cloud_msg_free()
 *       - NULL      If the input is invalid, unsupported, or allocation fails
 */
xiot_cloud_msg_t *xiot_cloud_msg_parse(const char *msg, int len);

/**
 * @brief  Release a parsed XIOT cloud message
 *
 * @param[in]  msg  Message returned by xiot_cloud_msg_parse(); NULL is accepted
 */
void xiot_cloud_msg_free(xiot_cloud_msg_t *msg);

/**
 * @brief  Release values owned by an action result
 *
 *         The result object itself and its description are not released. The action
 *         argument pointer and count are reset after release.
 *
 * @param[in,out]  result  Action result to clear; NULL is accepted
 */
void xiot_action_result_release(xiot_action_result_t *result);

#ifdef __cplusplus
}
#endif

#endif /* XIOT_PROTOCOL_H */
