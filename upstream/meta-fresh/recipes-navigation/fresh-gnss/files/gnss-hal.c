/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "gnss-hal.h"

#include <gbinder.h>

#define HAL_NAME GNSS_PKG("2.1") "IGnss/default"

static const GBinderClientIfaceInfo client_ifaces[] = {
    { GNSS_PKG("2.1") "IGnss", GNSS_LAST_2_1 },
    { GNSS_PKG("2.0") "IGnss", GNSS_LAST_2_0 },
    { GNSS_PKG("1.1") "IGnss", GNSS_LAST_1_1 },
    { GNSS_PKG("1.0") "IGnss", GNSS_LAST_1_0 },
};

static const char *const callback_ifaces[] = {
    GNSS_PKG("2.1") "IGnssCallback",
    GNSS_PKG("2.0") "IGnssCallback",
    GNSS_PKG("1.1") "IGnssCallback",
    GNSS_PKG("1.0") "IGnssCallback",
    NULL,
};

struct call {
    GnssHal *hal;
    guint code;
    GBinderLocalRequest *req;
    int optional; /* a refusal is not an error */
    void (*done)(GnssHal *h);
};

struct gnss_hal {
    GBinderServiceManager *sm;
    GBinderRemoteObject *remote;
    GBinderClient *client;
    GBinderLocalObject *callback;
    gulong death;
    GQueue queue;      /* struct call; one transaction at a time, in order */
    struct call *busy;
    gulong busy_id;
    const struct gnss_hal_events *ev;
    void *user;
};

static const char *call_name(guint code)
{
    switch (code) {
    case GNSS_START: return "start";
    case GNSS_STOP: return "stop";
    case GNSS_INJECT_TIME: return "injectTime";
    case GNSS_INJECT_LOCATION: return "injectLocation";
    case GNSS_DELETE_AIDING_DATA: return "deleteAidingData";
    case GNSS_SET_POSITION_MODE_1_1: return "setPositionMode_1_1";
    case GNSS_SET_CALLBACK_2_1: return "setCallback_2_1";
    }
    return "?";
}

static void call_free(gpointer p)
{
    struct call *c = p;
    gbinder_local_request_unref(c->req);
    g_free(c);
}

static void next(GnssHal *h);

static void replied(GBinderClient *client, GBinderRemoteReply *reply, int status, void *user)
{
    struct call *c = user;
    GnssHal *h = c->hal;
    GBinderReader r;
    gint32 exception = 0;
    gboolean ok = TRUE;

    (void)client;
    h->busy = NULL;
    h->busy_id = 0;
    if (status == GBINDER_STATUS_OK && reply) {
        gbinder_remote_reply_init_reader(reply, &r);
        ok = gbinder_reader_read_int32(&r, &exception) && !exception;
        if (ok && c->code != GNSS_DELETE_AIDING_DATA && !(gbinder_reader_read_bool(&r, &ok) && ok))
            ok = FALSE;
    } else
        ok = FALSE;
    g_debug("%s: %s", call_name(c->code), ok ? "ok" : "refused");
    if (!ok && !c->optional) {
        char what[96];
        g_snprintf(what, sizeof(what), "%s: status %d, exception %d", call_name(c->code), status, exception);
        h->ev->error(what, h->user);
        return;
    }
    next(h);
    if (c->done)
        c->done(h); /* may close h */
}

static void next(GnssHal *h)
{
    if (h->busy)
        return;
    h->busy = g_queue_pop_head(&h->queue);
    if (h->busy)
        h->busy_id = gbinder_client_transact(h->client, h->busy->code, 0, h->busy->req, replied, call_free, h->busy);
}

static GBinderLocalRequest *request(GnssHal *h, guint code, GBinderWriter *w)
{
    GBinderLocalRequest *req = gbinder_client_new_request2(h->client, code);
    gbinder_local_request_init_writer(req, w);
    return req;
}

static void call(GnssHal *h, guint code, GBinderLocalRequest *req, int optional, void (*done)(GnssHal *))
{
    struct call *c = g_new0(struct call, 1);
    *c = (struct call){ h, code, req, optional, done };
    g_queue_push_tail(&h->queue, c);
    next(h);
}

static void report_ready(GnssHal *h) { h->ev->ready(h->user); }
static void report_stopped(GnssHal *h) { h->ev->stopped(h->user); }

void gnss_hal_start(GnssHal *h, int cold)
{
    GBinderWriter w;
    GBinderLocalRequest *req;

    req = request(h, GNSS_SET_CALLBACK_2_1, &w);
    gbinder_writer_append_local_object(&w, h->callback);
    call(h, GNSS_SET_CALLBACK_2_1, req, 0, NULL);

    req = request(h, GNSS_SET_POSITION_MODE_1_1, &w);
    gbinder_writer_append_int32(&w, GNSS_POSITION_MODE_STANDALONE);
    gbinder_writer_append_int32(&w, GNSS_RECURRENCE_PERIODIC);
    gbinder_writer_append_int32(&w, 1000); /* interval, ms */
    gbinder_writer_append_int32(&w, 0);    /* preferred accuracy */
    gbinder_writer_append_int32(&w, 0);    /* preferred time */
    gbinder_writer_append_bool(&w, FALSE); /* low power */
    call(h, GNSS_SET_POSITION_MODE_1_1, req, 0, NULL);

    if (cold) {
        req = request(h, GNSS_DELETE_AIDING_DATA, &w);
        gbinder_writer_append_int32(&w, 0xffff); /* GnssAidingData.DELETE_ALL */
        call(h, GNSS_DELETE_AIDING_DATA, req, 1, NULL);
    } else {
        h->ev->need_time(h->user);
        h->ev->need_location(h->user);
    }

    call(h, GNSS_START, request(h, GNSS_START, &w), 0, report_ready);
}

void gnss_hal_stop(GnssHal *h)
{
    GBinderWriter w;
    call(h, GNSS_STOP, request(h, GNSS_STOP, &w), 0, report_stopped);
}

void gnss_hal_inject_time(GnssHal *h, gint64 utc_ms, gint64 boottime_ms, gint32 uncertainty_ms)
{
    GBinderWriter w;
    GBinderLocalRequest *req = request(h, GNSS_INJECT_TIME, &w);
    gbinder_writer_append_int64(&w, utc_ms);
    gbinder_writer_append_int64(&w, boottime_ms);
    gbinder_writer_append_int32(&w, uncertainty_ms);
    call(h, GNSS_INJECT_TIME, req, 1, NULL);
}

void gnss_hal_inject_location(GnssHal *h, double lat, double lon, float acc)
{
    GBinderWriter w;
    GBinderLocalRequest *req = request(h, GNSS_INJECT_LOCATION, &w);
    gbinder_writer_append_double(&w, lat);
    gbinder_writer_append_double(&w, lon);
    gbinder_writer_append_float(&w, acc);
    call(h, GNSS_INJECT_LOCATION, req, 1, NULL);
}

static void satellites(GnssHal *h, guint code, GBinderReader *r)
{
    struct gnss_sv_2_1 out[128];
    gsize n = 0, i;

    if (code == GNSS_CB_SV_STATUS) {
        const struct gnss_sv_status *s = gbinder_reader_read_hidl_struct(r, struct gnss_sv_status);
        if (!s)
            return;
        n = MIN(s->count, G_N_ELEMENTS(s->sv));
        for (i = 0; i < n; i++)
            out[i] = (struct gnss_sv_2_1){ .v2_0 = { s->sv[i], s->sv[i].constellation } };
    } else if (code == GNSS_CB_SV_STATUS_2_0) {
        const struct gnss_sv_2_0 *s = gbinder_reader_read_hidl_type_vec(r, struct gnss_sv_2_0, &n);
        n = s ? MIN(n, G_N_ELEMENTS(out)) : 0;
        for (i = 0; i < n; i++)
            out[i] = (struct gnss_sv_2_1){ .v2_0 = s[i] };
    } else {
        const struct gnss_sv_2_1 *s = gbinder_reader_read_hidl_type_vec(r, struct gnss_sv_2_1, &n);
        n = s ? MIN(n, G_N_ELEMENTS(out)) : 0;
        for (i = 0; i < n; i++)
            out[i] = s[i];
    }
    h->ev->satellites(out, n, h->user);
}

static GBinderLocalReply *callback(GBinderLocalObject *obj, GBinderRemoteRequest *req, guint code,
                                   guint flags, int *status, void *user)
{
    GnssHal *h = user;
    GBinderReader r;

    (void)flags;
    gbinder_remote_request_init_reader(req, &r);
    switch (code) {
    case GNSS_CB_LOCATION:
    case GNSS_CB_LOCATION_2_0: {
        const struct gnss_location_2_0 *l2 = NULL;
        const struct gnss_location *l;
        if (code == GNSS_CB_LOCATION)
            l = gbinder_reader_read_hidl_struct(&r, struct gnss_location);
        else {
            l2 = gbinder_reader_read_hidl_struct(&r, struct gnss_location_2_0);
            l = l2 ? &l2->v1_0 : NULL;
        }
        if (l)
            h->ev->position(l, h->user);
        else
            g_warning("unreadable location (callback %u)", code);
        break;
    }
    case GNSS_CB_STATUS: {
        guint8 s;
        if (gbinder_reader_read_uint8(&r, &s))
            h->ev->engine(s, h->user);
        break;
    }
    case GNSS_CB_SV_STATUS:
    case GNSS_CB_SV_STATUS_2_0:
    case GNSS_CB_SV_STATUS_2_1:
        satellites(h, code, &r);
        break;
    case GNSS_CB_NMEA: {
        gint64 t;
        const char *s;
        if (gbinder_reader_read_int64(&r, &t) && (s = gbinder_reader_read_hidl_string_c(&r)))
            h->ev->nmea(t, s, h->user);
        break;
    }
    case GNSS_CB_REQUEST_TIME:
        g_debug("the HAL asks for the time");
        h->ev->need_time(h->user);
        break;
    case GNSS_CB_REQUEST_LOCATION:
    case GNSS_CB_REQUEST_LOCATION_2_0:
        g_debug("the HAL asks for a location");
        h->ev->need_location(h->user);
        break;
    case GNSS_CB_NAME:
        g_debug("HAL: %s", gbinder_reader_read_hidl_string_c(&r));
        break;
    case GNSS_CB_CAPABILITIES:
    case GNSS_CB_CAPABILITIES_2_0:
    case GNSS_CB_CAPABILITIES_2_1: {
        guint32 c;
        if (gbinder_reader_read_uint32(&r, &c))
            g_debug("capabilities 0x%x", c);
        break;
    }
    case GNSS_CB_SYSTEM_INFO:
    /* fresh-gnss holds a wake lock of its own all the time gpsd runs */
    case GNSS_CB_ACQUIRE_WAKELOCK:
    case GNSS_CB_RELEASE_WAKELOCK:
        break;
    default:
        *status = GBINDER_STATUS_FAILED;
        return NULL;
    }
    *status = GBINDER_STATUS_OK;
    return gbinder_local_reply_append_int32(gbinder_local_object_new_reply(obj), 0);
}

static void died(GBinderRemoteObject *obj, void *user)
{
    GnssHal *h = user;
    (void)obj;
    h->ev->error("the HAL died", h->user);
}

GnssHal *gnss_hal_open(const char *dev, const struct gnss_hal_events *ev, void *user)
{
    GnssHal *h = g_new0(GnssHal, 1);
    int status = 0;

    h->ev = ev;
    h->user = user;
    g_queue_init(&h->queue);
    h->sm = gbinder_servicemanager_new(dev);
    if (h->sm && gbinder_servicemanager_is_present(h->sm))
        /* not a reference of our own */
        h->remote = gbinder_remote_object_ref(gbinder_servicemanager_get_service_sync(h->sm, HAL_NAME, &status));
    if (!h->remote) {
        gnss_hal_close(h);
        return NULL;
    }
    h->client = gbinder_client_new2(h->remote, client_ifaces, G_N_ELEMENTS(client_ifaces));
    h->callback = gbinder_servicemanager_new_local_object2(h->sm, callback_ifaces, callback, h);
    h->death = gbinder_remote_object_add_death_handler(h->remote, died, h);
    return h;
}

void gnss_hal_close(GnssHal *h)
{
    struct call *c;

    if (!h)
        return;
    if (h->busy) /* freed with its transaction, without replied() */
        gbinder_client_cancel(h->client, h->busy_id);
    while ((c = g_queue_pop_head(&h->queue)))
        call_free(c);
    if (h->callback)
        gbinder_local_object_drop(h->callback);
    if (h->client)
        gbinder_client_unref(h->client);
    if (h->remote) {
        gbinder_remote_object_remove_handler(h->remote, h->death);
        gbinder_remote_object_unref(h->remote);
    }
    if (h->sm)
        gbinder_servicemanager_unref(h->sm);
    g_free(h);
}
