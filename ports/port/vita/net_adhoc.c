/*
 * net_adhoc.c  The PS Vita's AdHoc link (net_adhoc.h). As the system's own games and the ports that do it: SceNet
 * and the PSP-net AdHoc modules, the system's AdHoc dialog (SCE_NETCHECK_DIALOG_MODE_PSP_ADHOC_CONN) to join the
 * group, then one PDP socket (datagrams, like UDP) on PORT for the game's packets, broadcast to FF:FF:FF:FF:FF:FF.
 * The dialog is drawn over the game's frames (rd_vgl_dialog while it runs).
 */

#include <stdlib.h>
#include <string.h>

#include <psp2/apputil.h>
#include <psp2/common_dialog.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/net/net.h>
#include <psp2/net/netctl.h>
#include <psp2/netcheck_dialog.h>
#include <psp2/pspnet_adhoc.h>
#include <psp2/pspnet_adhocctl.h>
#include <psp2/sysmodule.h>

#include "naomi_host.h"
#include "net_adhoc.h"
#include "rd_vgl.h"

#define PRODUCT "MVC200002"     /* the AdHoc product id and the dialog's NP id: the app's title id */
#define PORT 31902
#define PDP_BUFFER 0x8000
#define NET_MEMORY (1024 * 1024)

static void* net_memory;
static int net_on, ctl_on, adhoc_on, adhocctl_on;
static int pdp = -1;
static SceNetEtherAddr self;
static const SceNetEtherAddr everyone = { { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff } };

const SceNetEtherAddr* net_adhoc_self(void) {
    return &self;
}

static int module(int id) {
    return sceSysmoduleIsLoaded(id) == SCE_SYSMODULE_LOADED || sceSysmoduleLoadModule(id) >= 0;
}

/* the system's AdHoc dialog, until it closes: 1 when the console is in the group */
static int dialog(void) {
    static SceNetCheckDialogParam param;
    static SceNetAdhocctlGroupName group;
    SceNetCheckDialogResult result;
    int rc, waited = 0;
    sceNetCheckDialogParamInit(&param);
    memset(&group, 0, sizeof group);
    param.groupName = &group;
    memcpy(param.npCommunicationId.data, PRODUCT, 9);
    param.npCommunicationId.term = '\0';
    param.npCommunicationId.num = 0;
    param.mode = SCE_NETCHECK_DIALOG_MODE_PSP_ADHOC_CONN;
    param.timeoutUs = 0;
    rd_vgl_dialog(1);
    rc = sceNetCheckDialogInit(&param);
    if (rc < 0) {
        rd_vgl_dialog(0);
        host_log("net: the AdHoc dialog refused (%08X)", (unsigned)rc);
        return 0;
    }
    while (sceNetCheckDialogGetStatus() == SCE_COMMON_DIALOG_STATUS_RUNNING) {
        sceKernelDelayThread(16000);
        waited += 16;
    }
    memset(&result, 0, sizeof result);
    sceNetCheckDialogGetResult(&result);
    sceNetCheckDialogTerm();
    rd_vgl_dialog(0);
    host_log("net: the AdHoc dialog closed after %d ms: %08X", waited, (unsigned)result.result);
    return result.result == SCE_COMMON_DIALOG_RESULT_OK;
}

int net_adhoc_open(void) {
    SceAppUtilInitParam ai;
    SceAppUtilBootParam ab;
    SceNetInitParam ni;
    SceNetAdhocctlAdhocId id;
    char mac[20];
    int rc;
    if (pdp >= 0) {
        return 1;
    }
    memset(&ai, 0, sizeof ai);
    memset(&ab, 0, sizeof ab);
    sceAppUtilInit(&ai, &ab);   /* busy when it already is */
    if (!module(SCE_SYSMODULE_NET)) {
        host_log("net: SceNet not loaded");
        return 0;
    }
    if (!net_on) {
        net_memory = net_memory != NULL ? net_memory : malloc(NET_MEMORY);
        memset(&ni, 0, sizeof ni);
        ni.memory = net_memory, ni.size = NET_MEMORY, ni.flags = 0;
        rc = sceNetInit(&ni);
        net_on = rc >= 0;
        host_log("net: sceNetInit %08X", (unsigned)rc);
    }
    if (!ctl_on) {
        rc = sceNetCtlInit();
        ctl_on = rc >= 0;
        host_log("net: sceNetCtlInit %08X", (unsigned)rc);
    }
    if (!module(SCE_SYSMODULE_PSPNET_ADHOC)) {
        host_log("net: the AdHoc module not loaded");
        return 0;
    }
    if (!adhoc_on) {
        rc = sceNetAdhocInit();
        adhoc_on = rc >= 0 || rc == (int)SCE_ERROR_NET_ADHOC_ALREADY_INITIALIZED;
        if (!adhoc_on) {
            host_log("net: sceNetAdhocInit %08X", (unsigned)rc);
            return 0;
        }
    }
    if (!adhocctl_on) {
        memset(&id, 0, sizeof id);
        id.type = SCE_NET_ADHOCCTL_ADHOCTYPE_RESERVED;
        memcpy(id.data, PRODUCT, SCE_NET_ADHOCCTL_ADHOCID_LEN);
        rc = sceNetAdhocctlInit(&id);
        adhocctl_on = rc >= 0 || rc == (int)SCE_ERROR_NET_ADHOCCTL_ALREADY_INITIALIZED;
        if (!adhocctl_on) {
            host_log("net: sceNetAdhocctlInit %08X", (unsigned)rc);
            return 0;
        }
    }
    if (!dialog()) {
        return 0;
    }
    if ((rc = sceNetAdhocctlGetEtherAddr(&self)) < 0) {
        host_log("net: no AdHoc address (%08X)", (unsigned)rc);
        return 0;
    }
    pdp = sceNetAdhocPdpCreate(&self, PORT, PDP_BUFFER, 0);
    if (pdp < 0) {
        host_log("net: no PDP socket (%08X)", (unsigned)pdp);
        pdp = -1;
        return 0;
    }
    sceNetEtherNtostr(&self, mac, sizeof mac);
    host_log("net: in the AdHoc group as %s, port %d", mac, PORT);
    return 1;
}

void net_adhoc_close(void) {
    if (pdp >= 0) {
        sceNetAdhocPdpDelete(pdp, 0);
        pdp = -1;
    }
    if (adhocctl_on) {
        sceNetAdhocctlTerm();
        adhocctl_on = 0;
    }
    if (adhoc_on) {
        sceNetAdhocTerm();
        adhoc_on = 0;
    }
    host_log("net: AdHoc closed");
}

int net_adhoc_send(const SceNetEtherAddr* to, const void* data, int len) {
    if (pdp < 0) {
        return -1;
    }
    return sceNetAdhocPdpSend(pdp, to != NULL ? to : &everyone, PORT, data, len, 0, 1);
}

int net_adhoc_recv(SceNetEtherAddr* from, void* buf, int max, unsigned timeout_us) {
    SceUShort16 port = 0;
    int len = max, rc;
    if (pdp < 0) {
        return -1;
    }
    rc = sceNetAdhocPdpRecv(pdp, from, &port, buf, &len, timeout_us, timeout_us == 0);
    if (rc == (int)SCE_ERROR_NET_ADHOC_WOULD_BLOCK || rc == (int)SCE_ERROR_NET_ADHOC_TIMEOUT) {
        return 0;
    }
    return rc < 0 ? rc : len;
}

/* ---- as a link of the rooms' (net_link.h) ---- */

#include <stdio.h>

#include "net_link.h"

static int adhoc_open(const char** why) {
    if (!net_adhoc_open()) {
        *why = "Not connected: the AdHoc connection was cancelled or failed.";
        return 0;
    }
    return 1;
}

static int adhoc_send(const NET_ADDR* to, const void* data, int len) {
    SceNetEtherAddr mac;
    if (to == NULL) {
        return net_adhoc_send(NULL, data, len);
    }
    memcpy(mac.data, to->b, 6);
    return net_adhoc_send(&mac, data, len);
}

static int adhoc_recv(NET_ADDR* from, void* buf, int max) {
    SceNetEtherAddr mac;
    int n = net_adhoc_recv(&mac, buf, max, 0);
    if (n > 0) {
        memset(from, 0, sizeof *from);
        memcpy(from->b, mac.data, 6);
    }
    return n;
}

static const NET_ADDR* adhoc_self(void) {
    static NET_ADDR a;
    memset(&a, 0, sizeof a);
    memcpy(a.b, self.data, 6);
    return &a;
}

static void adhoc_format(const NET_ADDR* a, char* out, int n) {
    snprintf(out, (size_t)n, "%02x:%02x:%02x:%02x:%02x:%02x", a->b[0], a->b[1], a->b[2], a->b[3], a->b[4], a->b[5]);
}

const NET_LINK net_link_adhoc = { "AdHoc", adhoc_open, net_adhoc_close, adhoc_send, adhoc_recv, adhoc_self,
                                  adhoc_format, 0 };
