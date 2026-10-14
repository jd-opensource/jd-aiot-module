#include <ctype.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#include <stddef.h>
#include <inttypes.h>
#include <limits.h>
#include <math.h>

#include <time.h>

#include "cJSON.h"
#include "hal_log.h"
#include "xcp_mem.h"
#include "xiot_protocol.h"

#define XIOT_INSTANCE_ID_BUFFER_SIZE    (256)
#define XIOT_INT64_BUFFER_SIZE          (21)
#define XIOT_DID_VECTOR_INITIAL_SIZE    (8)
#define XIOT_MAX_JSON_TOKENS            (2 * XIOT_PROTOCOL_MAX_COLLECTION_ITEMS)
#define XIOT_LOG_STRING_MAX_LENGTH      (96)
#define XIOT_TRANSMISSION_KEEPALIVE_MAX_SECONDS  (300)
/* Largest integer an IEEE 754 double represents exactly (2^53 - 1). cJSON
 * stores every JSON number as a double, so integers beyond this limit lose
 * precision before reaching the parser; they are rejected rather than
 * silently rounded. */
#define XIOT_MAX_SAFE_JSON_INTEGER      (9007199254740991.0)

#define XIOT_METHOD_RPC                 "urn:xiot:rpc"
#define XIOT_METHOD_PING                "urn:xiot:ping"
#define XIOT_METHOD_BYEBYE              "urn:xiot:bye-bye"
#define XIOT_METHOD_GET_PROP            "urn:xiot:get-properties"
#define XIOT_METHOD_SET_PROP            "urn:xiot:set-properties"
#define XIOT_METHOD_ACTION              "urn:xiot:invoke-actions"
#define XIOT_METHOD_GET_CHILD           "urn:xiot:get-children"
#define XIOT_METHOD_GET_ACCESS_KEY      "urn:xiot:get-access-key"
#define XIOT_METHOD_SET_ACCESS_KEY      "urn:xiot:set-access-key"
#define XIOT_METHOD_START_TRANSMISSION  "urn:xiot:start-transmission"
#define XIOT_METHOD_TRANSMIT            "urn:xiot:transmit"
#define XIOT_METHOD_STOP_TRANSMISSION   "urn:xiot:stop-transmission"
#define XIOT_METHOD_GET_TIMESTAMP       "urn:xiot:get-timestamp"

#define XIOT_TOPIC_DEVICE               "urn:xiot:device"
#define XIOT_TOPIC_OWNERSHIP            "urn:xiot:ownership"
#define XIOT_TOPIC_TRANSMISSION         "urn:xiot:transmission"
#define XIOT_TOPIC_CONNECTION           "urn:xiot:connection"

#define XIOT_TYPE_QUERY                 "query"
#define XIOT_TYPE_RESULT                "result"
#define XIOT_TYPE_ERROR                 "error"
#define XIOT_TYPE_CHILD_ADD             "children-added"
#define XIOT_TYPE_CHILD_REMOVE          "children-removed"
#define XIOT_TYPE_PROPERTIES_CHANGED    "properties-changed"
#define XIOT_TYPE_PROPERTIES_NOTIFY     "properties-notify"
#define XIOT_TYPE_EVENT_OCCURRED        "event-occurred"
#define XIOT_TYPE_SUMMARY_CHANGED       "summary-changed"
#define XIOT_TYPE_BIND                  "ownership-taken"
#define XIOT_TYPE_UNBIND                "ownership-disclaimed"
#define XIOT_TYPE_SESSION_CREATED       "session-created"
#define XIOT_TYPE_EXCEPTION             "exception"
#define XIOT_TYPE_STATUS_CHANGED        "status-changed"
#define XIOT_TYPE_TRANSMIT              "transmit"

#define XIOT_FIELD_IQ                   "iq"
#define XIOT_FIELD_MESSAGE              "message"
#define XIOT_FIELD_ID                   "id"
#define XIOT_FIELD_TYPE                 "type"
#define XIOT_FIELD_METHOD               "method"
#define XIOT_FIELD_TIMESTAMP            "timestamp"
#define XIOT_FIELD_CONTENT              "content"
#define XIOT_FIELD_PAYLOAD              "payload"
#define XIOT_FIELD_TOPIC                "topic"
#define XIOT_FIELD_DID                  "did"
#define XIOT_FIELD_PRODUCT_ID           "productId"
#define XIOT_FIELD_PRODUCT_VERSION      "productVersion"
#define XIOT_FIELD_VALUE                "value"

#define XIOT_FIELD_PROPERTIES           "properties"
#define XIOT_FIELD_PID                  "pid"
#define XIOT_FIELD_PIID                 "piid"
#define XIOT_FIELD_VALUES               "values"
#define XIOT_FIELD_ACTIONS              "actions"
#define XIOT_FIELD_AID                  "aid"
#define XIOT_FIELD_INPUT                "in"
#define XIOT_FIELD_OUTPUT               "out"
#define XIOT_FIELD_ARGUMENTS            "arguments"
#define XIOT_FIELD_EVENT                "event"
#define XIOT_FIELD_EID                  "eid"
#define XIOT_FIELD_OID                  "oid"
#define XIOT_FIELD_CHILDREN             "children"
#define XIOT_FIELD_SUMMARY              "summary"
#define XIOT_FIELD_ONLINE               "online"
#define XIOT_FIELD_PROTOCOL             "protocol"
#define XIOT_FIELD_PARENT_ID            "parentId"
#define XIOT_FIELD_STATUS               "status"
#define XIOT_FIELD_DESCRIPTION          "description"
#define XIOT_FIELD_KEY                  "key"
#define XIOT_FIELD_ORIGINATE            "originate"
#define XIOT_FIELD_RECEIVE              "receive"
#define XIOT_FIELD_TRANSMIT             "transmit"
#define XIOT_FIELD_SESSION_ID           "sessionId"
#define XIOT_FIELD_TARGET               "target"
#define XIOT_FIELD_WS                   "ws"
#define XIOT_FIELD_HOST                 "host"
#define XIOT_FIELD_PATH                 "path"
#define XIOT_FIELD_PARAMS               "params"
#define XIOT_FIELD_KEEPALIVE            "keepalive"
#define XIOT_FIELD_HEADERS              "headers"
#define XIOT_FIELD_EXCEPTION            "exception"
#define XIOT_FIELD_APP_ID               "appId"
#define XIOT_FIELD_OWNER_ID             "ownerId"
#define XIOT_FIELD_DATA                 "data"
#define XIOT_FIELD_READY                "ready"

/**
 * @brief  Interned device identifier collection
 */
typedef struct {
    size_t  count;     /*!< Number of identifiers */
    size_t  capacity;  /*!< Number of allocated pointer slots */
    char  **items;     /*!< Owned identifier strings */
} xiot_did_vector_t;

/**
 * @brief  Parsed message storage with private ownership metadata
 */
typedef struct {
    xiot_cloud_msg_t  message;     /*!< Public message; must remain the first member */
    xiot_did_vector_t did_vector;  /*!< Interned identifiers referenced by the public message */
} xiot_message_internal_t;

typedef cJSON_bool (*xiot_json_type_check_t)(const cJSON *item);

/**
 * @brief  Protocol method-to-message mapping entry
 */
typedef struct {
    const char      *method;  /*!< Wire method string */
    xiot_msg_type_t  type;    /*!< Parsed message type */
} xiot_method_map_t;

/**
 * @brief  Protocol message type mapping entry
 */
typedef struct {
    const char      *name;  /*!< Wire type string */
    xiot_msg_type_t  type;  /*!< Parsed message type */
} xiot_message_type_map_t;

static const xiot_method_map_t s_query_method_map[] = {
    {XIOT_METHOD_GET_PROP,  XIOT_MSG_TYPE_IQ_QUERY_READ_PROP},
    {XIOT_METHOD_SET_PROP,  XIOT_MSG_TYPE_IQ_QUERY_WRITE_PROP},
    {XIOT_METHOD_ACTION,    XIOT_MSG_TYPE_IQ_QUERY_INVOKE_ACTIONS},
    {XIOT_METHOD_GET_CHILD, XIOT_MSG_TYPE_IQ_QUERY_READ_CHILDS},
    {XIOT_METHOD_BYEBYE,    XIOT_MSG_TYPE_IQ_QUERY_BYEBYE},
    {XIOT_METHOD_PING,      XIOT_MSG_TYPE_IQ_QUERY_PING},
    {XIOT_METHOD_RPC,       XIOT_MSG_TYPE_IQ_QUERY_RPC},
};

static const xiot_method_map_t s_result_method_map[] = {
    {XIOT_METHOD_GET_ACCESS_KEY,     XIOT_MSG_TYPE_IQ_RESULT_GET_ACCESS_KEY},
    {XIOT_METHOD_SET_ACCESS_KEY,     XIOT_MSG_TYPE_IQ_RESULT_SET_ACCESS_KEY},
    {XIOT_METHOD_BYEBYE,             XIOT_MSG_TYPE_IQ_RESULT_BYEBYE},
    {XIOT_METHOD_PING,               XIOT_MSG_TYPE_IQ_RESULT_PING},
    {XIOT_METHOD_START_TRANSMISSION, XIOT_MSG_TYPE_IQ_RESULT_START_TRANSMISSION},
    {XIOT_METHOD_TRANSMIT,           XIOT_MSG_TYPE_IQ_RESULT_TRANSMIT},
    {XIOT_METHOD_STOP_TRANSMISSION,  XIOT_MSG_TYPE_IQ_RESULT_STOP_TRANSMISSION},
    {XIOT_METHOD_GET_TIMESTAMP,      XIOT_MSG_TYPE_IQ_RESULT_GET_TIMESTAMP},
};

static const xiot_message_type_map_t s_message_type_map[] = {
    {XIOT_TYPE_CHILD_ADD,          XIOT_MSG_TYPE_MESSAGE_CHILDREN_ADDED},
    {XIOT_TYPE_CHILD_REMOVE,       XIOT_MSG_TYPE_MESSAGE_CHILDREN_REMOVED},
    {XIOT_TYPE_PROPERTIES_CHANGED, XIOT_MSG_TYPE_MESSAGE_PROPERTIES_CHANGED},
    {XIOT_TYPE_EVENT_OCCURRED,     XIOT_MSG_TYPE_MESSAGE_EVENT_OCCURRED},
    {XIOT_TYPE_SUMMARY_CHANGED,    XIOT_MSG_TYPE_MESSAGE_SUMMARY_CHANGED},
    {XIOT_TYPE_BIND,               XIOT_MSG_TYPE_MESSAGE_DEV_BIND},
    {XIOT_TYPE_UNBIND,             XIOT_MSG_TYPE_MESSAGE_DEV_UNBIND},
    {XIOT_TYPE_STATUS_CHANGED,     XIOT_MSG_TYPE_MESSAGE_STATUS_CHANGED},
};

static char *xiot_string_duplicate(const char *source)
{
    return xcp_mem_strdup(source);
}

static bool xiot_string_is_empty(const char *value)
{
    return value == NULL || value[0] == '\0';
}

static bool xiot_json_input_is_within_limits(const char *message, size_t length)
{
    size_t depth = 0;
    size_t token_count = 0;
    bool in_string = false;
    bool escaped = false;

    for (size_t i = 0; i < length; ++i) {
        char character = message[i];
        if (in_string) {
            if (escaped) {
                escaped = false;
            } else if (character == '\\') {
                escaped = true;
            } else if (character == '"') {
                in_string = false;
            }
            continue;
        }

        if (character == '"') {
            in_string = true;
        } else if (character == '{' || character == '[') {
            ++depth;
            ++token_count;
            if (depth > XIOT_PROTOCOL_MAX_JSON_DEPTH || token_count > XIOT_MAX_JSON_TOKENS) {
                return false;
            }
        } else if (character == '}' || character == ']') {
            if (depth == 0) {
                return false;
            }
            --depth;
        } else if (character == ':' || character == ',') {
            ++token_count;
            if (token_count > XIOT_MAX_JSON_TOKENS) {
                return false;
            }
        }
    }

    return !in_string && depth == 0;
}

static int xiot_json_array_count_get(const cJSON *array, const char *name)
{
    int count = cJSON_GetArraySize(array);
    if (count > XIOT_PROTOCOL_MAX_COLLECTION_ITEMS) {
        hal_log_err("Parse message failed: array '%s' exceeds %d items", name, XIOT_PROTOCOL_MAX_COLLECTION_ITEMS);
        return -1;
    }
    return count;
}

static bool xiot_collection_args_are_valid(const void *items, int count)
{
    return count >= 0 && count <= XIOT_PROTOCOL_MAX_COLLECTION_ITEMS && (count == 0 || items != NULL);
}

static bool xiot_json_add_owned_item_to_object(cJSON *object, const char *name, cJSON *item)
{
    if (item == NULL) {
        return false;
    }
    if (!cJSON_AddItemToObject(object, name, item)) {
        cJSON_Delete(item);
        return false;
    }
    return true;
}

static bool xiot_json_add_owned_item_to_array(cJSON *array, cJSON *item)
{
    if (item == NULL) {
        return false;
    }
    if (!cJSON_AddItemToArray(array, item)) {
        cJSON_Delete(item);
        return false;
    }
    return true;
}

static cJSON *xiot_iq_create(const char *id, const char *type, const char *method, bool with_content,
                             cJSON **content_out)
{
    cJSON *root = cJSON_CreateObject();
    if (root == NULL) {
        return NULL;
    }

    cJSON *iq = cJSON_AddObjectToObject(root, XIOT_FIELD_IQ);
    if (iq == NULL || cJSON_AddStringToObject(iq, XIOT_FIELD_ID, id) == NULL ||
        cJSON_AddStringToObject(iq, XIOT_FIELD_TYPE, type) == NULL ||
        cJSON_AddStringToObject(iq, XIOT_FIELD_METHOD, method) == NULL) {
        cJSON_Delete(root);
        return NULL;
    }

    if (with_content) {
        cJSON *content = cJSON_AddObjectToObject(iq, XIOT_FIELD_CONTENT);
        if (content == NULL) {
            cJSON_Delete(root);
            return NULL;
        }
        if (content_out != NULL) {
            *content_out = content;
        }
    }

    return root;
}

static cJSON *xiot_message_create(const char *id, const char *type, cJSON **payload_out)
{
    cJSON *root = cJSON_CreateObject();
    if (root == NULL) {
        return NULL;
    }

    cJSON *message = cJSON_AddObjectToObject(root, XIOT_FIELD_MESSAGE);
    if (message == NULL || cJSON_AddStringToObject(message, XIOT_FIELD_ID, id) == NULL ||
        cJSON_AddStringToObject(message, XIOT_FIELD_TOPIC, XIOT_TOPIC_DEVICE) == NULL ||
        cJSON_AddStringToObject(message, XIOT_FIELD_TYPE, type) == NULL) {
        cJSON_Delete(root);
        return NULL;
    }

    cJSON *payload = cJSON_AddObjectToObject(message, XIOT_FIELD_PAYLOAD);
    if (payload == NULL || cJSON_AddNumberToObject(payload, XIOT_FIELD_TIMESTAMP, (double)time(NULL)) == NULL) {
        cJSON_Delete(root);
        return NULL;
    }

    if (payload_out != NULL) {
        *payload_out = payload;
    }
    return root;
}

static bool xiot_device_summary_is_valid(const xiot_dev_summary_t *summary)
{
    return summary != NULL && !xiot_string_is_empty(summary->did) && !xiot_string_is_empty(summary->protocol) &&
           !xiot_string_is_empty(summary->parentId);
}

static bool xiot_device_summary_add(cJSON *object, const xiot_dev_summary_t *device, bool include_did)
{
    if (include_did && cJSON_AddStringToObject(object, XIOT_FIELD_DID, device->did) == NULL) {
        return false;
    }

    cJSON *summary = cJSON_AddObjectToObject(object, XIOT_FIELD_SUMMARY);
    if (summary == NULL) {
        return false;
    }

    if (device->dev_type != NULL) {
        if (cJSON_AddStringToObject(summary, XIOT_FIELD_TYPE, device->dev_type) == NULL) {
            return false;
        }
    } else if (cJSON_AddNumberToObject(summary, XIOT_FIELD_PRODUCT_ID, device->pid) == NULL ||
               cJSON_AddNumberToObject(summary, XIOT_FIELD_PRODUCT_VERSION, device->feature_version) == NULL) {
        return false;
    }

    return cJSON_AddBoolToObject(summary, XIOT_FIELD_ONLINE, device->online != 0) != NULL &&
           cJSON_AddStringToObject(summary, XIOT_FIELD_PROTOCOL, device->protocol) != NULL &&
           cJSON_AddStringToObject(summary, XIOT_FIELD_PARENT_ID, device->parentId) != NULL;
}

static bool xiot_instance_id_format(char *buffer, size_t buffer_size, const char *did, uint16_t siid, uint16_t iid)
{
    if (buffer == NULL || buffer_size == 0U || xiot_string_is_empty(did)) {
        return false;
    }

    int written = snprintf(buffer, buffer_size, "%s.%" PRIu16 ".%" PRIu16, did, siid, iid);
    return written >= 0 && (size_t)written < buffer_size;
}

static void xiot_property_value_release(xiot_prop_val_t *value);

static void xiot_property_value_array_release(xiot_prop_val_t *values, int count)
{
    if (values == NULL) {
        return;
    }

    for (int i = 0; i < count; ++i) {
        xiot_property_value_release(&values[i]);
    }
    xcp_mem_free(values);
}

static void xiot_property_value_release(xiot_prop_val_t *value)
{
    if (value == NULL) {
        return;
    }

    if (value->type == XIOT_PROPERTY_TYPE_COMBINATION) {
        xiot_props_t *properties = value->p;
        if (properties != NULL) {
            xiot_property_value_array_release(properties->vals, properties->prop_cnt);
            xcp_mem_free(properties->infos);
            xcp_mem_free(properties);
        }
        value->p = NULL;
    } else if (value->type == XIOT_PROPERTY_TYPE_STRING) {
        xcp_mem_free(value->s);
        value->s = NULL;
    }
    value->type = XIOT_PROPERTY_TYPE_UNKNOWN;
}

static void xiot_action_release(xiot_action_t *action)
{
    if (action == NULL) {
        return;
    }

    for (int i = 0; i < action->arg_cnt; ++i) {
        xiot_property_value_array_release(action->args[i].vals, action->args[i].val_cnt);
        action->args[i].vals = NULL;
        action->args[i].val_cnt = 0;
    }
    xcp_mem_free(action->args);
    action->args = NULL;
    action->arg_cnt = 0;
}

static void xiot_action_array_release(xiot_action_t *actions, int count)
{
    if (actions == NULL) {
        return;
    }

    for (int i = 0; i < count; ++i) {
        xiot_action_release(&actions[i]);
    }
    xcp_mem_free(actions);
}

static void xiot_did_vector_release(xiot_did_vector_t *vector)
{
    if (vector == NULL) {
        return;
    }

    for (size_t i = 0; i < vector->count; ++i) {
        xcp_mem_free(vector->items[i]);
    }
    xcp_mem_free(vector->items);
    vector->items = NULL;
    vector->count = 0;
    vector->capacity = 0;
}

static bool xiot_did_vector_reserve(xiot_did_vector_t *vector)
{
    if (vector->count < vector->capacity) {
        return true;
    }

    size_t new_capacity = vector->capacity == 0U ? XIOT_DID_VECTOR_INITIAL_SIZE : vector->capacity * 2U;
    if (new_capacity < vector->capacity || new_capacity > XIOT_PROTOCOL_MAX_COLLECTION_ITEMS) {
        new_capacity = XIOT_PROTOCOL_MAX_COLLECTION_ITEMS;
    }
    if (vector->count >= new_capacity) {
        hal_log_err("Intern device identifier failed: identifier limit reached");
        return false;
    }

    char **new_items = xcp_mem_realloc_copy(vector->items, vector->capacity * sizeof(*vector->items),
                                            new_capacity * sizeof(*vector->items));
    if (new_items == NULL) {
        hal_log_err("Intern device identifier failed: no memory for index");
        return false;
    }

    vector->items = new_items;
    vector->capacity = new_capacity;
    return true;
}

static const char *xiot_did_get(xiot_did_vector_t *vector, const char *did, size_t did_length)
{
    for (size_t i = 0; i < vector->count; ++i) {
        if (strlen(vector->items[i]) == did_length && memcmp(vector->items[i], did, did_length) == 0) {
            return vector->items[i];
        }
    }

    if (did_length == SIZE_MAX || !xiot_did_vector_reserve(vector)) {
        return NULL;
    }

    char *new_did = xcp_mem_malloc(did_length + 1U);
    if (new_did == NULL) {
        hal_log_err("Intern device identifier failed: no memory for %u bytes", (unsigned)(did_length + 1U));
        return NULL;
    }
    memcpy(new_did, did, did_length);
    new_did[did_length] = '\0';

    vector->items[vector->count] = new_did;
    ++vector->count;
    return new_did;
}

static bool xiot_u16_span_parse(const char *start, const char *end, uint16_t *value_out)
{
    if (start == NULL || end == NULL || value_out == NULL || start >= end) {
        return false;
    }

    uint32_t value = 0;
    for (const char *cursor = start; cursor < end; ++cursor) {
        if (*cursor < '0' || *cursor > '9') {
            return false;
        }
        uint32_t digit = (uint32_t)(*cursor - '0');
        if (value > (UINT16_MAX - digit) / 10) {
            return false;
        }
        value = value * 10 + digit;
    }

    *value_out = (uint16_t)value;
    return true;
}

static int xiot_instance_id_parse(const char *instance_id, xiot_did_vector_t *did_vector, const char **did_out,
                                  uint16_t *siid_out, uint16_t *iid_out)
{
    if (instance_id == NULL || did_vector == NULL || did_out == NULL || siid_out == NULL || iid_out == NULL) {
        hal_log_err("Parse instance identifier failed: invalid arguments");
        return -1;
    }

    const char *did_end = strchr(instance_id, '.');
    const char *siid_start = did_end == NULL ? NULL : did_end + 1;
    const char *siid_end = siid_start == NULL ? NULL : strchr(siid_start, '.');
    const char *iid_start = siid_end == NULL ? NULL : siid_end + 1;
    const char *iid_end = iid_start == NULL ? NULL : iid_start + strlen(iid_start);

    uint16_t siid = 0;
    uint16_t iid = 0;
    if (did_end == NULL || did_end == instance_id || siid_end == NULL ||
        !xiot_u16_span_parse(siid_start, siid_end, &siid) || !xiot_u16_span_parse(iid_start, iid_end, &iid)) {
        hal_log_err("Parse instance identifier failed: expected did.siid.iid, got '%.*s'",
                    XIOT_LOG_STRING_MAX_LENGTH, instance_id);
        return -1;
    }

    const char *did = xiot_did_get(did_vector, instance_id, (size_t)(did_end - instance_id));
    if (did == NULL) {
        return -1;
    }

    *did_out = did;
    *siid_out = siid;
    *iid_out = iid;
    return 0;
}

static int xiot_property_id_parse(const char *property_id, xiot_prop_info_t *info, xiot_did_vector_t *did_vector)
{
    return xiot_instance_id_parse(property_id, did_vector, &info->did, &info->siid, &info->piid);
}

static int xiot_action_id_parse(const char *action_id, xiot_action_info_t *info, xiot_did_vector_t *did_vector)
{
    return xiot_instance_id_parse(action_id, did_vector, &info->did, &info->siid, &info->aiid);
}

static int xiot_json_get_field(const cJSON *parent, const char *name, xiot_json_type_check_t type_check,
                               cJSON **field_out)
{
    cJSON *field = cJSON_GetObjectItemCaseSensitive(parent, name);
    if (field == NULL || (type_check != NULL && !type_check(field))) {
        hal_log_err("Parse message failed: field '%s' is missing or has an invalid type", name);
        return -1;
    }

    *field_out = field;
    return 0;
}

static cJSON_bool xiot_json_is_property_value(const cJSON *item)
{
    return item != NULL && !cJSON_IsObject(item) && !cJSON_IsNull(item);
}

static bool xiot_json_number_to_u16(const cJSON *item, uint16_t *value_out)
{
    double value = cJSON_GetNumberValue(item);
    if (!isfinite(value) || value < 0.0 || value > UINT16_MAX || floor(value) != value) {
        return false;
    }

    *value_out = (uint16_t)value;
    return true;
}

static int xiot_property_value_parse(const cJSON *json_value, xiot_prop_val_t *value, bool allow_combination)
{
    if (cJSON_IsBool(json_value)) {
        value->type = XIOT_PROPERTY_TYPE_BOOL;
        value->u = (uint32_t)cJSON_IsTrue(json_value);
        return 0;
    }

    if (cJSON_IsString(json_value)) {
        value->s = xiot_string_duplicate(cJSON_GetStringValue(json_value));
        if (value->s == NULL) {
            hal_log_err("Parse property value failed: no memory for string");
            return -1;
        }
        value->type = XIOT_PROPERTY_TYPE_STRING;
        return 0;
    }

    if (cJSON_IsNumber(json_value)) {
        double number = cJSON_GetNumberValue(json_value);
        if (!isfinite(number)) {
            hal_log_err("Parse property value failed: number is not finite");
            return -1;
        }

        if (floor(number) != number) {
            value->type = XIOT_PROPERTY_TYPE_NUMBER;
            value->f = number;
        } else if (number >= INT32_MIN && number <= INT32_MAX) {
            value->type = XIOT_PROPERTY_TYPE_INT32;
            value->i = (int32_t)number;
        } else if (number >= -XIOT_MAX_SAFE_JSON_INTEGER && number <= XIOT_MAX_SAFE_JSON_INTEGER) {
            value->type = XIOT_PROPERTY_TYPE_INT64;
            value->i64 = (int64_t)number;
        } else {
            hal_log_err("Parse property value failed: integer exceeds exact JSON range");
            return -1;
        }
        return 0;
    }

    if (!cJSON_IsArray(json_value) || !allow_combination) {
        hal_log_err("Parse property value failed: unsupported JSON value type");
        return -1;
    }

    xiot_props_t *properties = xcp_mem_calloc(1, sizeof(*properties));
    if (properties == NULL) {
        hal_log_err("Parse property value failed: no memory for combination");
        return -1;
    }

    int count = xiot_json_array_count_get(json_value, XIOT_FIELD_VALUE);
    if (count < 0) {
        goto fail;
    }
    if (count > 0) {
        properties->infos = xcp_mem_calloc((size_t)count, sizeof(*properties->infos));
        properties->vals = xcp_mem_calloc((size_t)count, sizeof(*properties->vals));
        if (properties->infos == NULL || properties->vals == NULL) {
            hal_log_err("Parse property value failed: no memory for combination entries");
            goto fail;
        }
    }

    int index = 0;
    cJSON *entry = NULL;
    cJSON_ArrayForEach(entry, json_value) {
        cJSON *piid = NULL;
        cJSON *entry_value = NULL;
        if (!cJSON_IsObject(entry)) {
            hal_log_err("Parse property combination failed: entry %d is not an object", index);
            goto fail;
        }
        if (xiot_json_get_field(entry, XIOT_FIELD_PIID, cJSON_IsNumber, &piid) != 0 ||
            xiot_json_get_field(entry, XIOT_FIELD_VALUE, xiot_json_is_property_value, &entry_value) != 0) {
            goto fail;
        }
        if (!xiot_json_number_to_u16(piid, &properties->infos[index].piid)) {
            hal_log_err("Parse property combination failed: piid at index %d is out of range", index);
            goto fail;
        }
        if (xiot_property_value_parse(entry_value, &properties->vals[index], false) != 0) {
            goto fail;
        }
        ++properties->prop_cnt;
        ++index;
    }

    value->type = XIOT_PROPERTY_TYPE_COMBINATION;
    value->p = properties;
    return 0;

fail:
    xiot_property_value_array_release(properties->vals, properties->prop_cnt);
    xcp_mem_free(properties->infos);
    xcp_mem_free(properties);
    return -1;
}

static int xiot_read_properties_parse(const cJSON *content, xiot_query_read_prop_params_t *read_properties,
                                      xiot_did_vector_t *did_vector)
{
    cJSON *properties = NULL;
    if (xiot_json_get_field(content, XIOT_FIELD_PROPERTIES, cJSON_IsArray, &properties) != 0) {
        return -1;
    }

    int count = xiot_json_array_count_get(properties, XIOT_FIELD_PROPERTIES);
    if (count < 0) {
        return -1;
    }
    if (count > 0) {
        read_properties->info = xcp_mem_calloc((size_t)count, sizeof(*read_properties->info));
        if (read_properties->info == NULL) {
            hal_log_err("Parse property read query failed: no memory for properties");
            return -1;
        }
    }

    int index = 0;
    cJSON *property = NULL;
    cJSON_ArrayForEach(property, properties) {
        if (!cJSON_IsString(property)) {
            hal_log_err("Parse property read query failed: property %d is not a string", index);
            return -1;
        }
        if (xiot_property_id_parse(cJSON_GetStringValue(property), &read_properties->info[index], did_vector) != 0) {
            return -1;
        }
        ++read_properties->prop_cnt;
        ++index;
    }
    return 0;
}

static int xiot_write_properties_parse(const cJSON *content, xiot_query_write_prop_params_t *write_properties,
                                       xiot_did_vector_t *did_vector)
{
    cJSON *properties = NULL;
    if (xiot_json_get_field(content, XIOT_FIELD_PROPERTIES, cJSON_IsArray, &properties) != 0) {
        return -1;
    }

    int count = xiot_json_array_count_get(properties, XIOT_FIELD_PROPERTIES);
    if (count < 0) {
        return -1;
    }
    if (count > 0) {
        write_properties->info = xcp_mem_calloc((size_t)count, sizeof(*write_properties->info));
        write_properties->vals = xcp_mem_calloc((size_t)count, sizeof(*write_properties->vals));
        if (write_properties->info == NULL || write_properties->vals == NULL) {
            hal_log_err("Parse property write query failed: no memory for properties");
            return -1;
        }
    }

    int index = 0;
    cJSON *property = NULL;
    cJSON_ArrayForEach(property, properties) {
        cJSON *pid = NULL;
        cJSON *json_value = NULL;
        if (!cJSON_IsObject(property)) {
            hal_log_err("Parse property write query failed: property %d is not an object", index);
            return -1;
        }
        if (xiot_json_get_field(property, XIOT_FIELD_PID, cJSON_IsString, &pid) != 0 ||
            xiot_json_get_field(property, XIOT_FIELD_VALUE, xiot_json_is_property_value, &json_value) != 0) {
            return -1;
        }
        if (xiot_property_id_parse(cJSON_GetStringValue(pid), &write_properties->info[index], did_vector) != 0 ||
            xiot_property_value_parse(json_value, &write_properties->vals[index], true) != 0) {
            return -1;
        }
        ++write_properties->prop_cnt;
        ++index;
    }
    return 0;
}

static int xiot_property_values_parse(const cJSON *json_values, xiot_prop_arg_t *argument)
{
    int count = xiot_json_array_count_get(json_values, XIOT_FIELD_VALUES);
    if (count < 0) {
        return -1;
    }
    if (count > 0) {
        argument->vals = xcp_mem_calloc((size_t)count, sizeof(*argument->vals));
        if (argument->vals == NULL) {
            hal_log_err("Parse action argument failed: no memory for values");
            return -1;
        }
    }

    cJSON *json_value = NULL;
    cJSON_ArrayForEach(json_value, json_values) {
        if (xiot_property_value_parse(json_value, &argument->vals[argument->val_cnt], true) != 0) {
            xiot_property_value_array_release(argument->vals, argument->val_cnt);
            argument->vals = NULL;
            argument->val_cnt = 0;
            return -1;
        }
        ++argument->val_cnt;
    }
    return 0;
}

static int xiot_action_arguments_parse(const cJSON *json_arguments, xiot_action_t *action)
{
    int count = xiot_json_array_count_get(json_arguments, XIOT_FIELD_INPUT);
    if (count < 0) {
        return -1;
    }
    if (count > 0) {
        action->args = xcp_mem_calloc((size_t)count, sizeof(*action->args));
        if (action->args == NULL) {
            hal_log_err("Parse action failed: no memory for arguments");
            return -1;
        }
    }

    int index = 0;
    cJSON *json_argument = NULL;
    cJSON_ArrayForEach(json_argument, json_arguments) {
        cJSON *piid = NULL;
        cJSON *values = NULL;
        if (!cJSON_IsObject(json_argument)) {
            hal_log_err("Parse action failed: argument %d is not an object", index);
            xiot_action_release(action);
            return -1;
        }
        if (xiot_json_get_field(json_argument, XIOT_FIELD_PIID, cJSON_IsNumber, &piid) != 0 ||
            xiot_json_get_field(json_argument, XIOT_FIELD_VALUES, cJSON_IsArray, &values) != 0) {
            xiot_action_release(action);
            return -1;
        }
        if (!xiot_json_number_to_u16(piid, &action->args[index].info.piid)) {
            hal_log_err("Parse action failed: piid at index %d is out of range", index);
            xiot_action_release(action);
            return -1;
        }
        if (xiot_property_values_parse(values, &action->args[index]) != 0) {
            xiot_action_release(action);
            return -1;
        }
        ++action->arg_cnt;
        ++index;
    }
    return 0;
}

static int xiot_actions_parse(const cJSON *content, xiot_query_action_params_t *action_query,
                              xiot_did_vector_t *did_vector)
{
    cJSON *actions = NULL;
    if (xiot_json_get_field(content, XIOT_FIELD_ACTIONS, cJSON_IsArray, &actions) != 0) {
        return -1;
    }

    int count = xiot_json_array_count_get(actions, XIOT_FIELD_ACTIONS);
    if (count < 0) {
        return -1;
    }
    if (count > 0) {
        action_query->actions = xcp_mem_calloc((size_t)count, sizeof(*action_query->actions));
        if (action_query->actions == NULL) {
            hal_log_err("Parse action query failed: no memory for actions");
            return -1;
        }
    }

    int index = 0;
    cJSON *json_action = NULL;
    cJSON_ArrayForEach(json_action, actions) {
        cJSON *aid = NULL;
        if (!cJSON_IsObject(json_action)) {
            hal_log_err("Parse action query failed: action %d is not an object", index);
            return -1;
        }
        if (xiot_json_get_field(json_action, XIOT_FIELD_AID, cJSON_IsString, &aid) != 0 ||
            xiot_action_id_parse(cJSON_GetStringValue(aid), &action_query->actions[index].info, did_vector) != 0) {
            return -1;
        }

        cJSON *input = cJSON_GetObjectItemCaseSensitive(json_action, XIOT_FIELD_INPUT);
        if (input != NULL && !cJSON_IsArray(input)) {
            hal_log_err("Parse action query failed: input at index %d is not an array", index);
            return -1;
        }
        if (input != NULL && xiot_action_arguments_parse(input, &action_query->actions[index]) != 0) {
            return -1;
        }
        ++action_query->action_cnt;
        ++index;
    }
    return 0;
}

static int xiot_child_query_parse(const cJSON *content, xiot_query_child_params_t *child_query)
{
    cJSON *did = NULL;
    if (xiot_json_get_field(content, XIOT_FIELD_DID, cJSON_IsString, &did) != 0) {
        return -1;
    }

    const char *did_value = cJSON_GetStringValue(did);
    if (did_value[0] == '\0') {
        hal_log_err("Parse child query failed: device identifier is empty");
        return -1;
    }
    child_query->parent_did = xiot_string_duplicate(did_value);
    if (child_query->parent_did == NULL) {
        hal_log_err("Parse child query failed: no memory for device identifier");
        return -1;
    }
    return 0;
}

static int xiot_access_key_result_parse(const cJSON *content, xiot_result_get_access_key_t *access_key_result)
{
    cJSON *key = NULL;
    if (xiot_json_get_field(content, XIOT_FIELD_KEY, cJSON_IsString, &key) != 0) {
        return -1;
    }

    const char *key_value = cJSON_GetStringValue(key);
    if (key_value[0] == '\0') {
        hal_log_err("Parse access-key result failed: key is empty");
        return -1;
    }
    access_key_result->access_key = xiot_string_duplicate(key_value);
    if (access_key_result->access_key == NULL) {
        hal_log_err("Parse access-key result failed: no memory for key");
        return -1;
    }
    return 0;
}

static int xiot_timestamp_result_parse(const cJSON *content, xiot_result_get_timestamp_t *timestamp_result)
{
    cJSON *receive = NULL;
    cJSON *transmit = NULL;
    if (xiot_json_get_field(content, XIOT_FIELD_RECEIVE, cJSON_IsString, &receive) != 0 ||
        xiot_json_get_field(content, XIOT_FIELD_TRANSMIT, cJSON_IsString, &transmit) != 0) {
        return -1;
    }

    const char *receive_value = cJSON_GetStringValue(receive);
    const char *transmit_value = cJSON_GetStringValue(transmit);
    if (receive_value[0] == '\0' || transmit_value[0] == '\0') {
        hal_log_err("Parse timestamp result failed: timestamp is empty");
        return -1;
    }

    timestamp_result->receive = xiot_string_duplicate(receive_value);
    timestamp_result->transmit = xiot_string_duplicate(transmit_value);
    if (timestamp_result->receive == NULL || timestamp_result->transmit == NULL) {
        xcp_mem_free(timestamp_result->receive);
        xcp_mem_free(timestamp_result->transmit);
        timestamp_result->receive = NULL;
        timestamp_result->transmit = NULL;
        hal_log_err("Parse timestamp result failed: no memory for timestamps");
        return -1;
    }
    return 0;
}

static int xiot_rpc_query_parse(cJSON *content, xiot_query_rpc_params_t *rpc_query)
{
    cJSON *did = NULL;
    cJSON *data = NULL;
    if (xiot_json_get_field(content, XIOT_FIELD_DID, cJSON_IsString, &did) != 0 ||
        xiot_json_get_field(content, XIOT_FIELD_DATA, cJSON_IsObject, &data) != 0) {
        return -1;
    }

    const char *did_value = cJSON_GetStringValue(did);
    if (did_value[0] == '\0') {
        hal_log_err("Parse RPC query failed: device identifier is empty");
        return -1;
    }

    rpc_query->did = xiot_string_duplicate(did_value);
    if (rpc_query->did == NULL) {
        hal_log_err("Parse RPC query failed: no memory for device identifier");
        return -1;
    }

    rpc_query->data = cJSON_DetachItemViaPointer(content, data);
    if (rpc_query->data == NULL) {
        xcp_mem_free(rpc_query->did);
        rpc_query->did = NULL;
        hal_log_err("Parse RPC query failed: could not detach data payload");
        return -1;
    }
    return 0;
}

static int xiot_iq_content_parse(cJSON *content, xiot_cloud_msg_t *message, xiot_did_vector_t *did_vector)
{
    switch (message->type) {
        case XIOT_MSG_TYPE_IQ_RESULT_PING:
        case XIOT_MSG_TYPE_IQ_QUERY_PING:
        case XIOT_MSG_TYPE_IQ_QUERY_BYEBYE:
        case XIOT_MSG_TYPE_IQ_RESULT_BYEBYE:
        case XIOT_MSG_TYPE_IQ_RESULT_SET_ACCESS_KEY:
        case XIOT_MSG_TYPE_IQ_RESULT_START_TRANSMISSION:
        case XIOT_MSG_TYPE_IQ_RESULT_TRANSMIT:
        case XIOT_MSG_TYPE_IQ_RESULT_STOP_TRANSMISSION:
        case XIOT_MSG_TYPE_IQ_ERROR:
            return 0;
        default:
            break;
    }

    if (content == NULL) {
        hal_log_err("Parse IQ message failed: content is missing");
        return -1;
    }

    switch (message->type) {
        case XIOT_MSG_TYPE_IQ_QUERY_WRITE_PROP:
            return xiot_write_properties_parse(content, &message->write_prop, did_vector);
        case XIOT_MSG_TYPE_IQ_QUERY_READ_PROP:
            return xiot_read_properties_parse(content, &message->read_prop, did_vector);
        case XIOT_MSG_TYPE_IQ_QUERY_INVOKE_ACTIONS:
            return xiot_actions_parse(content, &message->action_invoke, did_vector);
        case XIOT_MSG_TYPE_IQ_QUERY_READ_CHILDS:
            return xiot_child_query_parse(content, &message->query_child);
        case XIOT_MSG_TYPE_IQ_RESULT_GET_ACCESS_KEY:
            return xiot_access_key_result_parse(content, &message->get_key);
        case XIOT_MSG_TYPE_IQ_RESULT_GET_TIMESTAMP:
            return xiot_timestamp_result_parse(content, &message->get_timestamp);
        case XIOT_MSG_TYPE_IQ_QUERY_RPC:
            return xiot_rpc_query_parse(content, &message->rpc);
        default:
            hal_log_err("Parse IQ message failed: unsupported message type %d", message->type);
            return -1;
    }
}

static xiot_msg_type_t xiot_method_type_find(const char *method, const xiot_method_map_t *map, size_t map_size)
{
    for (size_t i = 0; i < map_size; ++i) {
        if (strcmp(method, map[i].method) == 0) {
            return map[i].type;
        }
    }
    return XIOT_MSG_TYPE_ERROR;
}

static int xiot_iq_parse(const cJSON *iq, xiot_message_internal_t *internal_message)
{
    cJSON *id = NULL;
    cJSON *type = NULL;
    if (xiot_json_get_field(iq, XIOT_FIELD_ID, cJSON_IsString, &id) != 0 ||
        xiot_json_get_field(iq, XIOT_FIELD_TYPE, cJSON_IsString, &type) != 0) {
        return -1;
    }

    cJSON *content = cJSON_GetObjectItemCaseSensitive(iq, XIOT_FIELD_CONTENT);
    if (content != NULL && !cJSON_IsObject(content)) {
        hal_log_err("Parse IQ message failed: content has an invalid type");
        return -1;
    }

    const char *type_name = cJSON_GetStringValue(type);
    if (strcmp(type_name, XIOT_TYPE_ERROR) == 0) {
        internal_message->message.type = XIOT_MSG_TYPE_IQ_ERROR;
    } else {
        cJSON *method = NULL;
        if (xiot_json_get_field(iq, XIOT_FIELD_METHOD, cJSON_IsString, &method) != 0) {
            return -1;
        }

        const char *method_name = cJSON_GetStringValue(method);
        if (strcmp(type_name, XIOT_TYPE_QUERY) == 0) {
            internal_message->message.type = xiot_method_type_find(
                method_name, s_query_method_map, sizeof(s_query_method_map) / sizeof(s_query_method_map[0]));
        } else if (strcmp(type_name, XIOT_TYPE_RESULT) == 0) {
            internal_message->message.type = xiot_method_type_find(
                method_name, s_result_method_map, sizeof(s_result_method_map) / sizeof(s_result_method_map[0]));
        } else {
            hal_log_err("Parse IQ message failed: unsupported type '%.*s'", XIOT_LOG_STRING_MAX_LENGTH, type_name);
            return -1;
        }

        if (internal_message->message.type == XIOT_MSG_TYPE_ERROR) {
            hal_log_err("Parse IQ message failed: unsupported method '%.*s' for type '%.*s'",
                        XIOT_LOG_STRING_MAX_LENGTH, method_name, XIOT_LOG_STRING_MAX_LENGTH, type_name);
            return -1;
        }
    }

    const char *id_value = cJSON_GetStringValue(id);
    if (id_value[0] == '\0') {
        hal_log_err("Parse IQ message failed: identifier is empty");
        return -1;
    }
    internal_message->message.id = xiot_string_duplicate(id_value);
    if (internal_message->message.id == NULL) {
        hal_log_err("Parse IQ message failed: no memory for identifier");
        return -1;
    }

    return xiot_iq_content_parse(content, &internal_message->message, &internal_message->did_vector);
}

static int xiot_bind_payload_parse(const cJSON *payload, xiot_message_bind_info_t *bind_info)
{
    cJSON *app_id = NULL;
    cJSON *owner_id = NULL;
    cJSON *did = NULL;
    if (xiot_json_get_field(payload, XIOT_FIELD_APP_ID, cJSON_IsString, &app_id) != 0 ||
        xiot_json_get_field(payload, XIOT_FIELD_OWNER_ID, cJSON_IsString, &owner_id) != 0 ||
        xiot_json_get_field(payload, XIOT_FIELD_DID, cJSON_IsString, &did) != 0) {
        return -1;
    }

    const char *app_id_value = cJSON_GetStringValue(app_id);
    const char *owner_id_value = cJSON_GetStringValue(owner_id);
    const char *did_value = cJSON_GetStringValue(did);
    if (app_id_value[0] == '\0' || owner_id_value[0] == '\0' || did_value[0] == '\0') {
        hal_log_err("Parse ownership message failed: identifier is empty");
        return -1;
    }

    bind_info->appId = xiot_string_duplicate(app_id_value);
    bind_info->ownerId = xiot_string_duplicate(owner_id_value);
    bind_info->did = xiot_string_duplicate(did_value);
    if (bind_info->appId == NULL || bind_info->ownerId == NULL || bind_info->did == NULL) {
        xcp_mem_free(bind_info->appId);
        xcp_mem_free(bind_info->ownerId);
        xcp_mem_free(bind_info->did);
        bind_info->appId = NULL;
        bind_info->ownerId = NULL;
        bind_info->did = NULL;
        hal_log_err("Parse ownership message failed: no memory for payload");
        return -1;
    }
    return 0;
}

static int xiot_status_changed_payload_parse(const cJSON *payload, xiot_message_status_changed_t *status_changed)
{
    cJSON *ready = NULL;
    if (xiot_json_get_field(payload, XIOT_FIELD_READY, cJSON_IsBool, &ready) != 0) {
        return -1;
    }

    status_changed->ready = (bool)cJSON_IsTrue(ready);
    return 0;
}

static xiot_msg_type_t xiot_message_type_find(const char *type_name)
{
    for (size_t i = 0; i < sizeof(s_message_type_map) / sizeof(s_message_type_map[0]); ++i) {
        if (strcmp(type_name, s_message_type_map[i].name) == 0) {
            return s_message_type_map[i].type;
        }
    }
    return XIOT_MSG_TYPE_ERROR;
}

static int xiot_transmission_message_parse(const cJSON *payload, const char *type_name, xiot_cloud_msg_t *message)
{
    cJSON *session_id = NULL;
    if (xiot_json_get_field(payload, XIOT_FIELD_SESSION_ID, cJSON_IsString, &session_id) != 0) {
        return -1;
    }

    const char *session_value = cJSON_GetStringValue(session_id);
    if (session_value[0] == '\0') {
        hal_log_err("Parse transmission message failed: session identifier is empty");
        return -1;
    }

    message->transmission.session_id = xiot_string_duplicate(session_value);
    if (message->transmission.session_id == NULL) {
        hal_log_err("Parse transmission message failed: no memory for session identifier");
        return -1;
    }

    if (strcmp(type_name, XIOT_TYPE_SESSION_CREATED) == 0) {
        message->type = XIOT_MSG_TYPE_MESSAGE_SESSION_CREATED;
        return 0;
    }

    if (strcmp(type_name, XIOT_TYPE_EXCEPTION) == 0) {
        cJSON *exception = NULL;
        if (xiot_json_get_field(payload, XIOT_FIELD_EXCEPTION, cJSON_IsString, &exception) != 0) {
            goto fail;
        }
        message->transmission.exception = xiot_string_duplicate(cJSON_GetStringValue(exception));
        if (message->transmission.exception == NULL) {
            hal_log_err("Parse transmission message failed: no memory for exception");
            goto fail;
        }
        message->type = XIOT_MSG_TYPE_MESSAGE_TRANSMISSION_ERROR;
        return 0;
    }

    hal_log_err("Parse transmission message failed: unsupported type '%.*s'", XIOT_LOG_STRING_MAX_LENGTH, type_name);

fail:
    xcp_mem_free(message->transmission.session_id);
    xcp_mem_free(message->transmission.exception);
    message->transmission.session_id = NULL;
    message->transmission.exception = NULL;
    return -1;
}

static int xiot_message_id_parse(const cJSON *json_message, bool is_transmission, xiot_cloud_msg_t *message)
{
    const cJSON *id = cJSON_GetObjectItemCaseSensitive(json_message, XIOT_FIELD_ID);
    if (id != NULL && !cJSON_IsString(id)) {
        hal_log_err("Parse message failed: field 'id' has an invalid type");
        return -1;
    }
    if (id == NULL && !is_transmission) {
        hal_log_err("Parse message failed: field 'id' is missing");
        return -1;
    }
    if (id == NULL) {
        return 0;
    }

    const char *id_value = cJSON_GetStringValue(id);
    if (id_value[0] == '\0') {
        hal_log_err("Parse message failed: identifier is empty");
        return -1;
    }
    message->id = xiot_string_duplicate(id_value);
    if (message->id == NULL) {
        hal_log_err("Parse message failed: no memory for identifier");
        return -1;
    }
    return 0;
}

static int xiot_ownership_message_parse(const char *type_name, const cJSON *payload, xiot_cloud_msg_t *message)
{
    message->type = xiot_message_type_find(type_name);
    bool is_ownership_type = message->type == XIOT_MSG_TYPE_MESSAGE_DEV_BIND ||
                             message->type == XIOT_MSG_TYPE_MESSAGE_DEV_UNBIND;
    if (!is_ownership_type) {
        hal_log_err("Parse message failed: type does not belong to ownership topic");
        return -1;
    }

    return xiot_bind_payload_parse(payload, &message->dev_bind_unbind);
}

static int xiot_connection_message_parse(const char *type_name, const cJSON *payload, xiot_cloud_msg_t *message)
{
    message->type = xiot_message_type_find(type_name);
    if (message->type != XIOT_MSG_TYPE_MESSAGE_STATUS_CHANGED) {
        hal_log_err("Parse message failed: type does not belong to connection topic");
        return -1;
    }

    return xiot_status_changed_payload_parse(payload, &message->status_changed);
}

static int xiot_device_message_parse(const char *type_name, xiot_cloud_msg_t *message)
{
    message->type = xiot_message_type_find(type_name);
    if (message->type == XIOT_MSG_TYPE_ERROR) {
        hal_log_err("Parse message failed: unsupported type '%.*s'", XIOT_LOG_STRING_MAX_LENGTH, type_name);
        return -1;
    }

    // bool is_ownership_type = message->type == XIOT_MSG_TYPE_MESSAGE_DEV_BIND ||
    //                          message->type == XIOT_MSG_TYPE_MESSAGE_DEV_UNBIND;
    // if (is_ownership_type) {
    //     hal_log_err("Parse message failed: type does not belong to device topic");
    //     return -1;
    // }
    /* Device-topic messages carry no payload beyond the shared fields. */
    return 0;
}

static int xiot_message_parse(const cJSON *json_message, xiot_message_internal_t *internal_message)
{
    cJSON *topic = NULL;
    cJSON *type = NULL;
    cJSON *payload = NULL;
    if (xiot_json_get_field(json_message, XIOT_FIELD_TOPIC, cJSON_IsString, &topic) != 0 ||
        xiot_json_get_field(json_message, XIOT_FIELD_TYPE, cJSON_IsString, &type) != 0 ||
        xiot_json_get_field(json_message, XIOT_FIELD_PAYLOAD, cJSON_IsObject, &payload) != 0) {
        return -1;
    }

    const char *topic_name = cJSON_GetStringValue(topic);
    const char *type_name = cJSON_GetStringValue(type);
    bool is_transmission = strcmp(topic_name, XIOT_TOPIC_TRANSMISSION) == 0;

    if (xiot_message_id_parse(json_message, is_transmission, &internal_message->message) != 0) {
        return -1;
    }

    if (is_transmission) {
        return xiot_transmission_message_parse(payload, type_name, &internal_message->message);
    }
    if (strcmp(topic_name, XIOT_TOPIC_OWNERSHIP) == 0) {
        return xiot_ownership_message_parse(type_name, payload, &internal_message->message);
    }
    if (strcmp(topic_name, XIOT_TOPIC_CONNECTION) == 0) {
        return xiot_connection_message_parse(type_name, payload, &internal_message->message);
    }
    if (strcmp(topic_name, XIOT_TOPIC_DEVICE) == 0) {
        return xiot_device_message_parse(type_name, &internal_message->message);
    }

    hal_log_err("Parse message failed: unsupported topic '%.*s'", XIOT_LOG_STRING_MAX_LENGTH, topic_name);
    return -1;
}

static cJSON *xiot_combination_value_create(const xiot_props_t *properties, size_t depth);

static cJSON *xiot_int64_value_create(int64_t value)
{
    char buffer[XIOT_INT64_BUFFER_SIZE];
    int written = snprintf(buffer, sizeof(buffer), "%" PRId64, value);
    if (written < 0 || (size_t)written >= sizeof(buffer)) {
        return NULL;
    }
    return cJSON_CreateRaw(buffer);
}

static cJSON *xiot_property_value_create_at_depth(const xiot_prop_val_t *value, size_t depth)
{
    if (value == NULL) {
        return NULL;
    }

    switch (value->type) {
        case XIOT_PROPERTY_TYPE_BOOL:
            return cJSON_CreateBool(value->u != 0U);
        case XIOT_PROPERTY_TYPE_UINT8:
            return value->u <= UINT8_MAX ? cJSON_CreateNumber(value->u) : NULL;
        case XIOT_PROPERTY_TYPE_UINT16:
            return value->u <= UINT16_MAX ? cJSON_CreateNumber(value->u) : NULL;
        case XIOT_PROPERTY_TYPE_UINT32:
            return cJSON_CreateNumber(value->u);
        case XIOT_PROPERTY_TYPE_INT8:
            return value->i >= INT8_MIN && value->i <= INT8_MAX ? cJSON_CreateNumber(value->i) : NULL;
        case XIOT_PROPERTY_TYPE_INT16:
            return value->i >= INT16_MIN && value->i <= INT16_MAX ? cJSON_CreateNumber(value->i) : NULL;
        case XIOT_PROPERTY_TYPE_INT32:
            return cJSON_CreateNumber(value->i);
        case XIOT_PROPERTY_TYPE_INT64:
            return xiot_int64_value_create(value->i64);
        case XIOT_PROPERTY_TYPE_FLOAT:
        case XIOT_PROPERTY_TYPE_NUMBER:
            return isfinite(value->f) ? cJSON_CreateNumber(value->f) : NULL;
        case XIOT_PROPERTY_TYPE_STRING:
            return value->s == NULL ? NULL : cJSON_CreateString(value->s);
        case XIOT_PROPERTY_TYPE_COMBINATION:
            return xiot_combination_value_create(value->p, depth);
        default:
            return NULL;
    }
}

static cJSON *xiot_property_value_create(const xiot_prop_val_t *value)
{
    return xiot_property_value_create_at_depth(value, 0U);
}

static cJSON *xiot_combination_value_create(const xiot_props_t *properties, size_t depth)
{
    if (depth >= XIOT_PROTOCOL_MAX_JSON_DEPTH || properties == NULL ||
        !xiot_collection_args_are_valid(properties->infos, properties->prop_cnt) ||
        (properties->prop_cnt > 0 && properties->vals == NULL)) {
        return NULL;
    }

    cJSON *array = cJSON_CreateArray();
    if (array == NULL) {
        return NULL;
    }

    for (int i = 0; i < properties->prop_cnt; ++i) {
        cJSON *entry = cJSON_CreateObject();
        if (entry == NULL || cJSON_AddNumberToObject(entry, XIOT_FIELD_PIID, properties->infos[i].piid) == NULL ||
            !xiot_json_add_owned_item_to_object(
                entry, XIOT_FIELD_VALUE, xiot_property_value_create_at_depth(&properties->vals[i], depth + 1U)) ||
            !cJSON_AddItemToArray(array, entry)) {
            cJSON_Delete(entry);
            cJSON_Delete(array);
            return NULL;
        }
    }
    return array;
}

static bool xiot_property_value_add(cJSON *property, const xiot_prop_val_t *value)
{
    return xiot_json_add_owned_item_to_object(property, XIOT_FIELD_VALUE, xiot_property_value_create(value));
}

static cJSON *xiot_property_argument_create(const xiot_prop_arg_t *argument)
{
    if (argument == NULL || !xiot_collection_args_are_valid(argument->vals, argument->val_cnt)) {
        return NULL;
    }

    cJSON *property = cJSON_CreateObject();
    if (property == NULL || cJSON_AddNumberToObject(property, XIOT_FIELD_PIID, argument->info.piid) == NULL) {
        cJSON_Delete(property);
        return NULL;
    }

    cJSON *values = cJSON_AddArrayToObject(property, XIOT_FIELD_VALUES);
    if (values == NULL) {
        cJSON_Delete(property);
        return NULL;
    }

    for (int i = 0; i < argument->val_cnt; ++i) {
        if (!xiot_json_add_owned_item_to_array(values, xiot_property_value_create(&argument->vals[i]))) {
            cJSON_Delete(property);
            return NULL;
        }
    }
    return property;
}

static cJSON *xiot_property_message_create(const char *id, const char *type, const xiot_prop_info_t infos[],
                                           const xiot_prop_val_t values[], int property_count)
{
    cJSON *payload = NULL;
    cJSON *root = xiot_message_create(id, type, &payload);
    if (root == NULL) {
        return NULL;
    }

    cJSON *properties = cJSON_AddArrayToObject(payload, XIOT_FIELD_PROPERTIES);
    if (properties == NULL) {
        cJSON_Delete(root);
        return NULL;
    }

    for (int i = 0; i < property_count; ++i) {
        char property_id[XIOT_INSTANCE_ID_BUFFER_SIZE];
        cJSON *property = cJSON_CreateObject();
        if (property == NULL ||
            !xiot_instance_id_format(property_id, sizeof(property_id), infos[i].did, infos[i].siid, infos[i].piid) ||
            cJSON_AddStringToObject(property, XIOT_FIELD_PID, property_id) == NULL ||
            !xiot_property_value_add(property, &values[i]) || !cJSON_AddItemToArray(properties, property)) {
            cJSON_Delete(property);
            cJSON_Delete(root);
            return NULL;
        }
    }
    return root;
}

static bool xiot_property_array_args_are_valid(const xiot_prop_info_t infos[], const xiot_prop_val_t values[],
                                               int property_count)
{
    if (!xiot_collection_args_are_valid(infos, property_count) || (property_count > 0 && values == NULL)) {
        return false;
    }
    for (int i = 0; i < property_count; ++i) {
        if (infos[i].did == NULL || infos[i].did[0] == '\0') {
            return false;
        }
    }
    return true;
}

void xiot_action_result_release(xiot_action_result_t *result)
{
    if (result == NULL) {
        return;
    }
    xiot_action_release(&result->action);
}

void xiot_cloud_msg_free(xiot_cloud_msg_t *message)
{
    if (message == NULL) {
        return;
    }

    xcp_mem_free(message->id);
    message->id = NULL;
    switch (message->type) {
        case XIOT_MSG_TYPE_IQ_QUERY_WRITE_PROP:
            xiot_property_value_array_release(message->write_prop.vals, message->write_prop.prop_cnt);
            xcp_mem_free(message->write_prop.info);
            break;
        case XIOT_MSG_TYPE_IQ_QUERY_READ_PROP:
            xcp_mem_free(message->read_prop.info);
            break;
        case XIOT_MSG_TYPE_IQ_QUERY_INVOKE_ACTIONS:
            xiot_action_array_release(message->action_invoke.actions, message->action_invoke.action_cnt);
            break;
        case XIOT_MSG_TYPE_IQ_QUERY_READ_CHILDS:
            xcp_mem_free(message->query_child.parent_did);
            break;
        case XIOT_MSG_TYPE_IQ_RESULT_GET_ACCESS_KEY:
            xcp_mem_free(message->get_key.access_key);
            break;
        case XIOT_MSG_TYPE_IQ_RESULT_GET_TIMESTAMP:
            xcp_mem_free(message->get_timestamp.receive);
            xcp_mem_free(message->get_timestamp.transmit);
            break;
        case XIOT_MSG_TYPE_MESSAGE_DEV_BIND:
        case XIOT_MSG_TYPE_MESSAGE_DEV_UNBIND:
            xcp_mem_free(message->dev_bind_unbind.appId);
            xcp_mem_free(message->dev_bind_unbind.ownerId);
            xcp_mem_free(message->dev_bind_unbind.did);
            break;
        case XIOT_MSG_TYPE_IQ_QUERY_RPC:
            xcp_mem_free(message->rpc.did);
            cJSON_Delete(message->rpc.data);
            break;
        case XIOT_MSG_TYPE_MESSAGE_SESSION_CREATED:
        case XIOT_MSG_TYPE_MESSAGE_TRANSMISSION_ERROR:
            xcp_mem_free(message->transmission.session_id);
            xcp_mem_free(message->transmission.exception);
            break;
        default:
            break;
    }

    xiot_message_internal_t *internal_message = (xiot_message_internal_t *)message;
    xiot_did_vector_release(&internal_message->did_vector);
    xcp_mem_free(internal_message);
}

xiot_cloud_msg_t *xiot_cloud_msg_parse(const char *message, int length)
{
    if (message == NULL || length <= 0) {
        hal_log_err("Parse cloud message failed: message is NULL or length is invalid");
        return NULL;
    }

    size_t json_length = (size_t)length;
    if (json_length > XIOT_PROTOCOL_MAX_MESSAGE_SIZE) {
        hal_log_err("Parse cloud message failed: message exceeds %u bytes", XIOT_PROTOCOL_MAX_MESSAGE_SIZE);
        return NULL;
    }
    if (message[json_length - 1] == '\0') {
        --json_length;
    }
    if (json_length == 0 || !xiot_json_input_is_within_limits(message, json_length)) {
        hal_log_err("Parse cloud message failed: JSON structure exceeds protocol limits");
        return NULL;
    }

    const char *parse_end = NULL;
    cJSON *root = cJSON_ParseWithLengthOpts(message, json_length, &parse_end, false);
    if (root == NULL || !cJSON_IsObject(root)) {
        hal_log_warn("Parse cloud message failed: root is not a valid JSON object");
        cJSON_Delete(root);
        return NULL;
    }

    const char *buffer_end = message + json_length;
    while (parse_end != NULL && parse_end < buffer_end && isspace((unsigned char)*parse_end)) {
        ++parse_end;
    }
    if (parse_end == NULL || parse_end != buffer_end) {
        hal_log_warn("Parse cloud message failed: trailing data after JSON object");
        cJSON_Delete(root);
        return NULL;
    }

    cJSON *iq = cJSON_GetObjectItemCaseSensitive(root, XIOT_FIELD_IQ);
    cJSON *json_message = cJSON_GetObjectItemCaseSensitive(root, XIOT_FIELD_MESSAGE);
    if ((iq == NULL && json_message == NULL) || (iq != NULL && json_message != NULL) ||
        (iq != NULL && !cJSON_IsObject(iq)) || (json_message != NULL && !cJSON_IsObject(json_message))) {
        hal_log_err("Parse cloud message failed: exactly one object field 'iq' or 'message' is required");
        cJSON_Delete(root);
        return NULL;
    }

    xiot_message_internal_t *internal_message = xcp_mem_calloc(1, sizeof(*internal_message));
    if (internal_message == NULL) {
        hal_log_err("Parse cloud message failed: no memory for result");
        cJSON_Delete(root);
        return NULL;
    }

    int result = json_message != NULL ? xiot_message_parse(json_message, internal_message)
                                      : xiot_iq_parse(iq, internal_message);
    cJSON_Delete(root);
    if (result != 0) {
        xiot_cloud_msg_free(&internal_message->message);
        return NULL;
    }
    return &internal_message->message;
}

cJSON *xiot_property_change_message_create(const char *id, const xiot_prop_info_t infos[],
                                           const xiot_prop_val_t values[], int property_count)
{
    if (xiot_string_is_empty(id) || !xiot_property_array_args_are_valid(infos, values, property_count)) {
        hal_log_err("Create properties-changed message failed: invalid arguments");
        return NULL;
    }

    cJSON *root = xiot_property_message_create(id, XIOT_TYPE_PROPERTIES_CHANGED, infos, values, property_count);
    if (root == NULL) {
        hal_log_err("Create properties-changed message failed: serialization or allocation failed");
    }
    return root;
}

cJSON *xiot_property_notify_message_create(const char *id, const xiot_prop_info_t infos[],
                                           const xiot_prop_val_t values[], int property_count)
{
    if (xiot_string_is_empty(id) || !xiot_property_array_args_are_valid(infos, values, property_count)) {
        hal_log_err("Create properties-notify message failed: invalid arguments");
        return NULL;
    }

    cJSON *root = xiot_property_message_create(id, XIOT_TYPE_PROPERTIES_NOTIFY, infos, values, property_count);
    if (root == NULL) {
        hal_log_err("Create properties-notify message failed: serialization or allocation failed");
    }
    return root;
}

cJSON *xiot_event_occurred_message_create(const char *id, const char *did, uint16_t siid, uint16_t eiid,
                                          const xiot_prop_arg_t arguments[], int argument_count)
{
    if (xiot_string_is_empty(id) || xiot_string_is_empty(did) ||
        !xiot_collection_args_are_valid(arguments, argument_count)) {
        hal_log_err("Create event-occurred message failed: invalid arguments");
        return NULL;
    }

    cJSON *payload = NULL;
    cJSON *root = xiot_message_create(id, XIOT_TYPE_EVENT_OCCURRED, &payload);
    cJSON *event = root == NULL ? NULL : cJSON_AddObjectToObject(payload, XIOT_FIELD_EVENT);
    char event_id[XIOT_INSTANCE_ID_BUFFER_SIZE];
    if (event == NULL || !xiot_instance_id_format(event_id, sizeof(event_id), did, siid, eiid) ||
        cJSON_AddStringToObject(event, XIOT_FIELD_EID, event_id) == NULL ||
        cJSON_AddStringToObject(event, XIOT_FIELD_OID, "") == NULL) {
        cJSON_Delete(root);
        hal_log_err("Create event-occurred message failed: serialization or allocation failed");
        return NULL;
    }

    cJSON *json_arguments = cJSON_AddArrayToObject(event, XIOT_FIELD_ARGUMENTS);
    if (json_arguments == NULL) {
        cJSON_Delete(root);
        hal_log_err("Create event-occurred message failed: no memory for arguments");
        return NULL;
    }

    for (int i = 0; i < argument_count; ++i) {
        if (!xiot_json_add_owned_item_to_array(json_arguments, xiot_property_argument_create(&arguments[i]))) {
            cJSON_Delete(root);
            hal_log_err("Create event-occurred message failed: invalid argument at index %d", i);
            return NULL;
        }
    }
    return root;
}

cJSON *xiot_summary_change_message_create(const char *id, const xiot_dev_summary_t *device_summary)
{
    if (xiot_string_is_empty(id) || !xiot_device_summary_is_valid(device_summary)) {
        hal_log_err("Create summary-changed message failed: invalid arguments");
        return NULL;
    }

    cJSON *payload = NULL;
    cJSON *root = xiot_message_create(id, XIOT_TYPE_SUMMARY_CHANGED, &payload);
    if (root == NULL || cJSON_AddStringToObject(payload, XIOT_FIELD_DID, device_summary->did) == NULL ||
        !xiot_device_summary_add(payload, device_summary, false)) {
        cJSON_Delete(root);
        hal_log_err("Create summary-changed message failed: serialization or allocation failed");
        return NULL;
    }
    return root;
}

cJSON *xiot_child_add_message_create(const char *id, const char *parent_did,
                                     const xiot_dev_summary_t device_summaries[], int device_count)
{
    if (xiot_string_is_empty(id) || xiot_string_is_empty(parent_did) ||
        !xiot_collection_args_are_valid(device_summaries, device_count)) {
        hal_log_err("Create children-added message failed: invalid arguments");
        return NULL;
    }
    for (int i = 0; i < device_count; ++i) {
        if (!xiot_device_summary_is_valid(&device_summaries[i])) {
            hal_log_err("Create children-added message failed: invalid device at index %d", i);
            return NULL;
        }
    }

    cJSON *payload = NULL;
    cJSON *root = xiot_message_create(id, XIOT_TYPE_CHILD_ADD, &payload);
    cJSON *children = root == NULL ? NULL : cJSON_AddArrayToObject(payload, XIOT_FIELD_CHILDREN);
    if (children == NULL || cJSON_AddStringToObject(payload, XIOT_FIELD_DID, parent_did) == NULL) {
        cJSON_Delete(root);
        hal_log_err("Create children-added message failed: serialization or allocation failed");
        return NULL;
    }

    for (int i = 0; i < device_count; ++i) {
        cJSON *child = cJSON_CreateObject();
        if (child == NULL || !xiot_device_summary_add(child, &device_summaries[i], true) ||
            !cJSON_AddItemToArray(children, child)) {
            cJSON_Delete(child);
            cJSON_Delete(root);
            hal_log_err("Create children-added message failed: serialization failed at index %d", i);
            return NULL;
        }
    }
    return root;
}

cJSON *xiot_child_remove_message_create(const char *id, const char *parent_did,
                                        const char *const device_ids[], int device_count)
{
    if (xiot_string_is_empty(id) || xiot_string_is_empty(parent_did) ||
        !xiot_collection_args_are_valid(device_ids, device_count)) {
        hal_log_err("Create children-removed message failed: invalid arguments");
        return NULL;
    }
    for (int i = 0; i < device_count; ++i) {
        if (device_ids[i] == NULL || device_ids[i][0] == '\0') {
            hal_log_err("Create children-removed message failed: device identifier %d is empty", i);
            return NULL;
        }
    }

    cJSON *payload = NULL;
    cJSON *root = xiot_message_create(id, XIOT_TYPE_CHILD_REMOVE, &payload);
    cJSON *children = root == NULL ? NULL : cJSON_AddArrayToObject(payload, XIOT_FIELD_CHILDREN);
    if (children == NULL || cJSON_AddStringToObject(payload, XIOT_FIELD_DID, parent_did) == NULL) {
        cJSON_Delete(root);
        hal_log_err("Create children-removed message failed: serialization or allocation failed");
        return NULL;
    }

    for (int i = 0; i < device_count; ++i) {
        if (!xiot_json_add_owned_item_to_array(children, cJSON_CreateString(device_ids[i]))) {
            cJSON_Delete(root);
            hal_log_err("Create children-removed message failed: no memory at index %d", i);
            return NULL;
        }
    }
    return root;
}

cJSON *xiot_action_result_iq_create(const char *id, const xiot_action_result_t results[], int result_count)
{
    if (xiot_string_is_empty(id) || !xiot_collection_args_are_valid(results, result_count)) {
        hal_log_err("Create action result IQ failed: invalid arguments");
        return NULL;
    }

    cJSON *content = NULL;
    cJSON *root = xiot_iq_create(id, XIOT_TYPE_RESULT, XIOT_METHOD_ACTION, true, &content);
    cJSON *actions = root == NULL ? NULL : cJSON_AddArrayToObject(content, XIOT_FIELD_ACTIONS);
    if (actions == NULL) {
        cJSON_Delete(root);
        hal_log_err("Create action result IQ failed: no memory for actions");
        return NULL;
    }

    for (int i = 0; i < result_count; ++i) {
        if (results[i].action.info.did == NULL || results[i].action.info.did[0] == '\0' ||
            !xiot_collection_args_are_valid(results[i].action.args, results[i].action.arg_cnt)) {
            cJSON_Delete(root);
            hal_log_err("Create action result IQ failed: invalid result at index %d", i);
            return NULL;
        }

        char action_id[XIOT_INSTANCE_ID_BUFFER_SIZE];
        cJSON *action = cJSON_CreateObject();
        if (action == NULL ||
            !xiot_instance_id_format(action_id, sizeof(action_id), results[i].action.info.did,
                                     results[i].action.info.siid, results[i].action.info.aiid) ||
            cJSON_AddStringToObject(action, XIOT_FIELD_AID, action_id) == NULL ||
            cJSON_AddNumberToObject(action, XIOT_FIELD_STATUS, results[i].status) == NULL ||
            (results[i].description != NULL &&
             cJSON_AddStringToObject(action, XIOT_FIELD_DESCRIPTION, results[i].description) == NULL)) {
            cJSON_Delete(action);
            cJSON_Delete(root);
            hal_log_err("Create action result IQ failed: invalid result at index %d", i);
            return NULL;
        }

        cJSON *output = cJSON_AddArrayToObject(action, XIOT_FIELD_OUTPUT);
        if (output == NULL) {
            cJSON_Delete(action);
            cJSON_Delete(root);
            hal_log_err("Create action result IQ failed: no memory for output at index %d", i);
            return NULL;
        }
        for (int j = 0; j < results[i].action.arg_cnt; ++j) {
            if (!xiot_json_add_owned_item_to_array(output,
                                                   xiot_property_argument_create(&results[i].action.args[j]))) {
                cJSON_Delete(action);
                cJSON_Delete(root);
                hal_log_err("Create action result IQ failed: invalid output %d for result %d", j, i);
                return NULL;
            }
        }
        if (!cJSON_AddItemToArray(actions, action)) {
            cJSON_Delete(action);
            cJSON_Delete(root);
            hal_log_err("Create action result IQ failed: no memory at index %d", i);
            return NULL;
        }
    }
    return root;
}

cJSON *xiot_property_write_result_iq_create(const char *id, const xiot_prop_info_t infos[],
                                            const xiot_prop_result_t results[], int property_count)
{
    if (xiot_string_is_empty(id) || !xiot_collection_args_are_valid(infos, property_count) ||
        (property_count > 0 && results == NULL)) {
        hal_log_err("Create property write result IQ failed: invalid arguments");
        return NULL;
    }

    cJSON *content = NULL;
    cJSON *root = xiot_iq_create(id, XIOT_TYPE_RESULT, XIOT_METHOD_SET_PROP, true, &content);
    cJSON *properties = root == NULL ? NULL : cJSON_AddArrayToObject(content, XIOT_FIELD_PROPERTIES);
    if (properties == NULL) {
        cJSON_Delete(root);
        hal_log_err("Create property write result IQ failed: no memory for properties");
        return NULL;
    }

    for (int i = 0; i < property_count; ++i) {
        char property_id[XIOT_INSTANCE_ID_BUFFER_SIZE];
        cJSON *property = cJSON_CreateObject();
        if (property == NULL ||
            !xiot_instance_id_format(property_id, sizeof(property_id), infos[i].did, infos[i].siid, infos[i].piid) ||
            cJSON_AddStringToObject(property, XIOT_FIELD_PID, property_id) == NULL ||
            cJSON_AddNumberToObject(property, XIOT_FIELD_STATUS, results[i].status) == NULL ||
            (results[i].description != NULL &&
             cJSON_AddStringToObject(property, XIOT_FIELD_DESCRIPTION, results[i].description) == NULL) ||
            !cJSON_AddItemToArray(properties, property)) {
            cJSON_Delete(property);
            cJSON_Delete(root);
            hal_log_err("Create property write result IQ failed: invalid result at index %d", i);
            return NULL;
        }
    }
    return root;
}

cJSON *xiot_property_read_result_iq_create(const char *id, const xiot_prop_info_t infos[],
                                           const xiot_prop_result_t results[], int property_count)
{
    if (xiot_string_is_empty(id) || !xiot_collection_args_are_valid(infos, property_count) ||
        (property_count > 0 && results == NULL)) {
        hal_log_err("Create property read result IQ failed: invalid arguments");
        return NULL;
    }

    cJSON *content = NULL;
    cJSON *root = xiot_iq_create(id, XIOT_TYPE_RESULT, XIOT_METHOD_GET_PROP, true, &content);
    cJSON *properties = root == NULL ? NULL : cJSON_AddArrayToObject(content, XIOT_FIELD_PROPERTIES);
    if (properties == NULL) {
        cJSON_Delete(root);
        hal_log_err("Create property read result IQ failed: no memory for properties");
        return NULL;
    }

    for (int i = 0; i < property_count; ++i) {
        char property_id[XIOT_INSTANCE_ID_BUFFER_SIZE];
        cJSON *property = cJSON_CreateObject();
        if (property == NULL ||
            !xiot_instance_id_format(property_id, sizeof(property_id), infos[i].did, infos[i].siid, infos[i].piid) ||
            cJSON_AddStringToObject(property, XIOT_FIELD_PID, property_id) == NULL) {
            cJSON_Delete(property);
            cJSON_Delete(root);
            hal_log_err("Create property read result IQ failed: invalid identifier at index %d", i);
            return NULL;
        }

        bool result_added;
        if (results[i].status != 0) {
            result_added = cJSON_AddNumberToObject(property, XIOT_FIELD_STATUS, results[i].status) != NULL &&
                           (results[i].description == NULL ||
                            cJSON_AddStringToObject(property, XIOT_FIELD_DESCRIPTION, results[i].description) != NULL);
        } else {
            result_added = xiot_property_value_add(property, &results[i].val);
        }
        if (!result_added || !cJSON_AddItemToArray(properties, property)) {
            cJSON_Delete(property);
            cJSON_Delete(root);
            hal_log_err("Create property read result IQ failed: invalid result at index %d", i);
            return NULL;
        }
    }
    return root;
}

cJSON *xiot_get_children_result_iq_create(const char *id, const xiot_dev_summary_t device_summaries[],
                                          int device_count)
{
    if (xiot_string_is_empty(id) || !xiot_collection_args_are_valid(device_summaries, device_count)) {
        hal_log_err("Create child query result IQ failed: invalid arguments");
        return NULL;
    }
    for (int i = 0; i < device_count; ++i) {
        if (!xiot_device_summary_is_valid(&device_summaries[i])) {
            hal_log_err("Create child query result IQ failed: invalid device at index %d", i);
            return NULL;
        }
    }

    cJSON *content = NULL;
    cJSON *root = xiot_iq_create(id, XIOT_TYPE_RESULT, XIOT_METHOD_GET_CHILD, true, &content);
    cJSON *children = root == NULL ? NULL : cJSON_AddArrayToObject(content, XIOT_FIELD_CHILDREN);
    if (children == NULL) {
        cJSON_Delete(root);
        hal_log_err("Create child query result IQ failed: no memory for children");
        return NULL;
    }

    for (int i = 0; i < device_count; ++i) {
        cJSON *child = cJSON_CreateObject();
        if (child == NULL || !xiot_device_summary_add(child, &device_summaries[i], true) ||
            !cJSON_AddItemToArray(children, child)) {
            cJSON_Delete(child);
            cJSON_Delete(root);
            hal_log_err("Create child query result IQ failed: serialization failed at index %d", i);
            return NULL;
        }
    }
    return root;
}

cJSON *xiot_get_access_key_query_iq_create(const char *id)
{
    if (xiot_string_is_empty(id)) {
        hal_log_err("Create access-key query IQ failed: id is NULL");
        return NULL;
    }

    cJSON *root = xiot_iq_create(id, XIOT_TYPE_QUERY, XIOT_METHOD_GET_ACCESS_KEY, false, NULL);
    if (root == NULL) {
        hal_log_err("Create access-key query IQ failed: allocation failed");
    }
    return root;
}

cJSON *xiot_set_access_key_query_iq_create(const char *id, const char *key)
{
    if (xiot_string_is_empty(id) || xiot_string_is_empty(key)) {
        hal_log_err("Create access-key update IQ failed: invalid arguments");
        return NULL;
    }

    cJSON *content = NULL;
    cJSON *root = xiot_iq_create(id, XIOT_TYPE_QUERY, XIOT_METHOD_SET_ACCESS_KEY, true, &content);
    if (root == NULL || cJSON_AddStringToObject(content, XIOT_FIELD_KEY, key) == NULL) {
        cJSON_Delete(root);
        hal_log_err("Create access-key update IQ failed: serialization or allocation failed");
        return NULL;
    }
    return root;
}

cJSON *xiot_get_timestamp_query_iq_create(const char *id, const char *timestamp)
{
    if (xiot_string_is_empty(id) || xiot_string_is_empty(timestamp)) {
        hal_log_err("Create timestamp query IQ failed: invalid arguments");
        return NULL;
    }

    cJSON *content = NULL;
    cJSON *root = xiot_iq_create(id, XIOT_TYPE_QUERY, XIOT_METHOD_GET_TIMESTAMP, true, &content);
    if (root == NULL || cJSON_AddStringToObject(content, XIOT_FIELD_ORIGINATE, timestamp) == NULL) {
        cJSON_Delete(root);
        hal_log_err("Create timestamp query IQ failed: serialization or allocation failed");
        return NULL;
    }
    return root;
}

static bool xiot_transmission_headers_add(cJSON *content, const xiot_transmission_header_t headers[],
                                          int header_cnt)
{
    if (!xiot_collection_args_are_valid(headers, header_cnt)) {
        return false;
    }

    cJSON *json_headers = cJSON_AddObjectToObject(content, XIOT_FIELD_HEADERS);
    if (json_headers == NULL) {
        return false;
    }

    for (int i = 0; i < header_cnt; ++i) {
        if (xiot_string_is_empty(headers[i].name) || xiot_string_is_empty(headers[i].value) ||
            cJSON_AddStringToObject(json_headers, headers[i].name, headers[i].value) == NULL) {
            return false;
        }
    }
    return true;
}

cJSON *xiot_start_transmission_query_iq_create(const char *id, const char *session_id, const char *host,
                                               const char *path, const char *params, int keepalive,
                                               const xiot_transmission_header_t headers[], int header_cnt)
{
    if (xiot_string_is_empty(id) || xiot_string_is_empty(session_id) || xiot_string_is_empty(host) ||
        xiot_string_is_empty(path) || keepalive < 0 || keepalive > XIOT_TRANSMISSION_KEEPALIVE_MAX_SECONDS) {
        hal_log_err("Create start-transmission query IQ failed: invalid arguments");
        return NULL;
    }

    cJSON *content = NULL;
    cJSON *root = xiot_iq_create(id, XIOT_TYPE_QUERY, XIOT_METHOD_START_TRANSMISSION, true, &content);
    if (root == NULL || cJSON_AddStringToObject(content, XIOT_FIELD_SESSION_ID, session_id) == NULL) {
        cJSON_Delete(root);
        hal_log_err("Create start-transmission query IQ failed: serialization or allocation failed");
        return NULL;
    }

    cJSON *target = cJSON_AddObjectToObject(content, XIOT_FIELD_TARGET);
    cJSON *ws = target == NULL ? NULL : cJSON_AddObjectToObject(target, XIOT_FIELD_WS);
    if (ws == NULL || cJSON_AddStringToObject(ws, XIOT_FIELD_HOST, host) == NULL ||
        cJSON_AddStringToObject(ws, XIOT_FIELD_PATH, path) == NULL) {
        cJSON_Delete(root);
        hal_log_err("Create start-transmission query IQ failed: serialization or allocation failed");
        return NULL;
    }

    if (!xiot_string_is_empty(params) &&
        cJSON_AddStringToObject(content, XIOT_FIELD_PARAMS, params) == NULL) {
        cJSON_Delete(root);
        hal_log_err("Create start-transmission query IQ failed: serialization or allocation failed");
        return NULL;
    }

    if (keepalive > 0 && cJSON_AddNumberToObject(content, XIOT_FIELD_KEEPALIVE, keepalive) == NULL) {
        cJSON_Delete(root);
        hal_log_err("Create start-transmission query IQ failed: serialization or allocation failed");
        return NULL;
    }

    if (header_cnt != 0 && !xiot_transmission_headers_add(content, headers, header_cnt)) {
        cJSON_Delete(root);
        hal_log_err("Create start-transmission query IQ failed: invalid header or allocation failed");
        return NULL;
    }
    return root;
}

cJSON *xiot_transmit_query_iq_create(const char *id, const char *session_id, const char *data)
{
    if (xiot_string_is_empty(id) || xiot_string_is_empty(session_id) || xiot_string_is_empty(data)) {
        hal_log_err("Create transmit query IQ failed: invalid arguments");
        return NULL;
    }

    cJSON *content = NULL;
    cJSON *root = xiot_iq_create(id, XIOT_TYPE_QUERY, XIOT_METHOD_TRANSMIT, true, &content);
    if (root == NULL || cJSON_AddStringToObject(content, XIOT_FIELD_SESSION_ID, session_id) == NULL ||
        cJSON_AddStringToObject(content, XIOT_FIELD_DATA, data) == NULL) {
        cJSON_Delete(root);
        hal_log_err("Create transmit query IQ failed: serialization or allocation failed");
        return NULL;
    }
    return root;
}

cJSON *xiot_transmit_message_create(const char *id, const char *did, const char *session_id, const char *data)
{
    if (xiot_string_is_empty(id) || xiot_string_is_empty(did) || xiot_string_is_empty(session_id) ||
        xiot_string_is_empty(data)) {
        hal_log_err("Create transmit message failed: invalid arguments");
        return NULL;
    }

    cJSON *root = cJSON_CreateObject();
    cJSON *message = root == NULL ? NULL : cJSON_AddObjectToObject(root, XIOT_FIELD_MESSAGE);
    if (message == NULL || cJSON_AddStringToObject(message, XIOT_FIELD_ID, id) == NULL ||
        cJSON_AddStringToObject(message, XIOT_FIELD_TOPIC, XIOT_TOPIC_TRANSMISSION) == NULL ||
        cJSON_AddStringToObject(message, XIOT_FIELD_TYPE, XIOT_TYPE_TRANSMIT) == NULL) {
        cJSON_Delete(root);
        hal_log_err("Create transmit message failed: serialization or allocation failed");
        return NULL;
    }

    cJSON *payload = cJSON_AddObjectToObject(message, XIOT_FIELD_PAYLOAD);
    if (payload == NULL || cJSON_AddStringToObject(payload, XIOT_FIELD_DID, did) == NULL ||
        cJSON_AddStringToObject(payload, XIOT_FIELD_SESSION_ID, session_id) == NULL ||
        cJSON_AddStringToObject(payload, XIOT_FIELD_DATA, data) == NULL) {
        cJSON_Delete(root);
        hal_log_err("Create transmit message failed: serialization or allocation failed");
        return NULL;
    }
    return root;
}

cJSON *xiot_stop_transmission_query_iq_create(const char *id, const char *session_id)
{
    if (xiot_string_is_empty(id) || xiot_string_is_empty(session_id)) {
        hal_log_err("Create stop-transmission query IQ failed: invalid arguments");
        return NULL;
    }

    cJSON *content = NULL;
    cJSON *root = xiot_iq_create(id, XIOT_TYPE_QUERY, XIOT_METHOD_STOP_TRANSMISSION, true, &content);
    if (root == NULL || cJSON_AddStringToObject(content, XIOT_FIELD_SESSION_ID, session_id) == NULL) {
        cJSON_Delete(root);
        hal_log_err("Create stop-transmission query IQ failed: serialization or allocation failed");
        return NULL;
    }
    return root;
}

cJSON *xiot_ping_iq_create(const char *id, int query)
{
    if (xiot_string_is_empty(id)) {
        hal_log_err("Create ping IQ failed: id is NULL");
        return NULL;
    }

    cJSON *root = xiot_iq_create(id, query != 0 ? XIOT_TYPE_QUERY : XIOT_TYPE_RESULT, XIOT_METHOD_PING, false, NULL);
    if (root == NULL) {
        hal_log_err("Create ping IQ failed: allocation failed");
    }
    return root;
}

cJSON *xiot_byebye_iq_create(const char *id, int query)
{
    if (xiot_string_is_empty(id)) {
        hal_log_err("Create disconnect IQ failed: id is NULL");
        return NULL;
    }

    cJSON *root =
        xiot_iq_create(id, query != 0 ? XIOT_TYPE_QUERY : XIOT_TYPE_RESULT, XIOT_METHOD_BYEBYE, false, NULL);
    if (root == NULL) {
        hal_log_err("Create disconnect IQ failed: allocation failed");
    }
    return root;
}

cJSON *xiot_rpc_result_iq_create(const char *id, const cJSON *data)
{
    if (xiot_string_is_empty(id) || data == NULL) {
        hal_log_err("Create RPC result IQ failed: invalid arguments");
        return NULL;
    }

    cJSON *data_copy = cJSON_Duplicate(data, true);
    if (data_copy == NULL) {
        hal_log_err("Create RPC result IQ failed: could not copy data");
        return NULL;
    }

    cJSON *content = NULL;
    cJSON *root = xiot_iq_create(id, XIOT_TYPE_RESULT, XIOT_METHOD_RPC, true, &content);
    if (root == NULL || !cJSON_AddItemToObject(content, XIOT_FIELD_DATA, data_copy)) {
        cJSON_Delete(data_copy);
        cJSON_Delete(root);
        hal_log_err("Create RPC result IQ failed: serialization or allocation failed");
        return NULL;
    }
    return root;
}
