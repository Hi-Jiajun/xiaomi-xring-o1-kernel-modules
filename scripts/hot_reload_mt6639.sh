#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Safe MT6639 R2 hot-reload helper for HarmonyOS NEXT 7.0 (toybox /bin/sh).
#
# Dual-copy loader precedence note (dijun_kmod_loader.c:357):
#   1st search path: /vendor/lib/modules/dijun/wlan_drv_gen4m_eap_6639.ko
#   2nd search path: /vendor_dlkm/lib/modules/wlan_drv_gen4m_eap_6639.ko
# MS_BIND alone on a booted system does NOT replace the module already resident
# in kernel RAM; live testing requires rmmod + insmod. Any future super.img
# repack or pre-kmod MS_BIND MUST update BOTH copies identically.
set -eu

KO_PATH="/data/local/tmp/wlan_drv_gen4m_eap_6639.ko"
EXPECTED_SHA256=""
REGDOM="CN"
IFNAME="wlan0"
CN_6GHZ_EXT="1"
CN_FW_DOMAIN_US="0"
REFCNT_TIMEOUT_SEC="15"
PCIE_TIMEOUT_SEC="5"
SYSROOT=""
BIN_DIR="/vendor/bin"
DRY_RUN=0
SKIP_SERVICES=0

FIRST_KMOD_COPY="/vendor/lib/modules/dijun/wlan_drv_gen4m_eap_6639.ko"
SECOND_KMOD_COPY="/vendor_dlkm/lib/modules/wlan_drv_gen4m_eap_6639.ko"

usage() {
    cat <<'EOF'
Usage: hot_reload_mt6639.sh [options]
  --ko <path>                 Path to signed wlan_drv_gen4m_eap_6639.ko (default: /data/local/tmp/wlan_drv_gen4m_eap_6639.ko)
  --expected-sha256 <hex>     Verify sha256sum of --ko before unloading old module
  --regdom <CC>               Regulatory domain for dijun_wlan_ctl on (default: CN)
  --ifname <name>             Primary Wi-Fi netdev name (default: wlan0)
  --cn-6ghz-ext <0|1>         Module param cn_6ghz_ext (default: 1)
  --cn-fw-domain-us <0|1>     Module param cn_fw_domain_us (default: 0)
  --refcnt-timeout-sec <sec>  Max wait for sysfs module refcnt == 0 (default: 15)
  --sysroot <dir>             Root prefix for /dev, /sys, /mnt, /data (default: /)
  --bin-dir <dir>             Vendor binary dir (default: /vendor/bin)
  --skip-services             Skip stop/start of userspace Wi-Fi daemons
  --dry-run                   Print planned sequence without modifying state
  -h, --help                  Show this help message
EOF
}

log() {
    printf '[hot_reload_mt6639] %s\n' "$*"
}

die() {
    printf '[hot_reload_mt6639][ERR] %s\n' "$*" >&2
    exit 1
}

sleep_step() {
    sleep 0.2 2>/dev/null || sleep 1
}

run_step() {
    if [ "$DRY_RUN" -eq 1 ]; then
        printf '[DRY-RUN] %s\n' "$*"
        return 0
    fi
    "$@"
}

while [ "$#" -gt 0 ]; do
    case "$1" in
        --ko)
            [ "$#" -ge 2 ] || die "--ko requires a value"
            KO_PATH="$2"
            shift 2
            ;;
        --expected-sha256)
            [ "$#" -ge 2 ] || die "--expected-sha256 requires a value"
            EXPECTED_SHA256="$2"
            shift 2
            ;;
        --regdom)
            [ "$#" -ge 2 ] || die "--regdom requires a value"
            REGDOM="$2"
            shift 2
            ;;
        --ifname)
            [ "$#" -ge 2 ] || die "--ifname requires a value"
            IFNAME="$2"
            shift 2
            ;;
        --cn-6ghz-ext)
            [ "$#" -ge 2 ] || die "--cn-6ghz-ext requires a value"
            CN_6GHZ_EXT="$2"
            shift 2
            ;;
        --cn-fw-domain-us)
            [ "$#" -ge 2 ] || die "--cn-fw-domain-us requires a value"
            CN_FW_DOMAIN_US="$2"
            shift 2
            ;;
        --refcnt-timeout-sec)
            [ "$#" -ge 2 ] || die "--refcnt-timeout-sec requires a value"
            REFCNT_TIMEOUT_SEC="$2"
            shift 2
            ;;
        --sysroot)
            [ "$#" -ge 2 ] || die "--sysroot requires a value"
            SYSROOT="$2"
            shift 2
            ;;
        --bin-dir)
            [ "$#" -ge 2 ] || die "--bin-dir requires a value"
            BIN_DIR="$2"
            shift 2
            ;;
        --skip-services)
            SKIP_SERVICES=1
            shift
            ;;
        --dry-run)
            DRY_RUN=1
            shift
            ;;
        -h|--help)
            usage
            exit 0
            ;;
        *)
            die "Unknown option: $1"
            ;;
    esac
done

case "$SYSROOT" in
    "/") SYSROOT="" ;;
    */) SYSROOT="${SYSROOT%/}" ;;
esac

case "$REFCNT_TIMEOUT_SEC" in
    ''|*[!0-9]*) die "Invalid --refcnt-timeout-sec: $REFCNT_TIMEOUT_SEC" ;;
esac

WMT_DEV="${SYSROOT}/dev/wmtWifi"
SYS_MOD_DIR="${SYSROOT}/sys/module/wlan_drv_gen4m_eap_6639"
SYS_REFCNT="${SYS_MOD_DIR}/refcnt"
SYS_PCI_DRV="${SYSROOT}/sys/bus/pci/drivers/wlan_drv_gen4m_eap_6639"
SYS_PHY_PATH="${SYSROOT}/sys/class/net/${IFNAME}/phy80211"
NV_PRIMARY="${SYSROOT}/mnt/vendor/nvdata/APCFG/APRDEB/WIFI"
NV_FALLBACK="${SYSROOT}/data/local/tmp/nvdata_ro/APCFG/APRDEB/WIFI"
HOTSPOT_CONF="${SYSROOT}/data/service/el1/public/wifi/hotspot_config.conf"

WLAN_CTL="${BIN_DIR}/dijun_wlan_ctl"
WMT_NVRAM_PUSH="${BIN_DIR}/wmt_nvram_push"
MT6639_CTL="${BIN_DIR}/dijun_mt6639_ctl"

log "Dual-copy precedence (dijun_kmod_loader.c:357): #1 ${FIRST_KMOD_COPY} -> #2 ${SECOND_KMOD_COPY}"
log "Note: Live replacement uses rmmod + insmod; super.img repack or pre-boot MS_BIND must update BOTH copies."

[ -f "$KO_PATH" ] && [ -s "$KO_PATH" ] || die "Kernel module not found or empty: $KO_PATH"

if [ -n "$EXPECTED_SHA256" ]; then
    set -- $(sha256sum "$KO_PATH")
    ACTUAL_SHA256="${1:-}"
    [ "$ACTUAL_SHA256" = "$EXPECTED_SHA256" ] || \
        die "SHA-256 mismatch for $KO_PATH: got=$ACTUAL_SHA256 expected=$EXPECTED_SHA256"
    log "SHA-256 verified: $ACTUAL_SHA256"
fi

if [ "$SKIP_SERVICES" -eq 0 ]; then
    log "Step 2: Stopping Wi-Fi userspace services"
    if [ "$DRY_RUN" -eq 1 ]; then
        printf '[DRY-RUN] service_control stop wifi_manager_service; service_control stop wpa_host; service_control stop wifi_host; killall wpa_supplicant hostapd\n'
    else
        service_control stop wifi_manager_service 2>/dev/null || true
        service_control stop wpa_host 2>/dev/null || true
        service_control stop wifi_host 2>/dev/null || true
        killall wpa_supplicant hostapd 2>/dev/null || true
    fi
fi

log "Step 3: Powering off MT6639 Wi-Fi cleanly via $WLAN_CTL off / $WMT_DEV"
if [ "$DRY_RUN" -eq 1 ]; then
    printf '[DRY-RUN] %s off || printf 0 > %s\n' "$WLAN_CTL" "$WMT_DEV"
else
    if ! "$WLAN_CTL" off 2>/dev/null; then
        [ -e "$WMT_DEV" ] || die "Cannot power off: $WLAN_CTL failed and $WMT_DEV missing"
        printf '0' > "$WMT_DEV" || die "Failed to write '0' to $WMT_DEV"
    fi
    if [ -d "$SYS_PCI_DRV" ]; then
        pcie_waited=0
        max_pcie_steps=$((PCIE_TIMEOUT_SEC * 5))
        while [ "$pcie_waited" -lt "$max_pcie_steps" ]; do
            has_bdf=0
            for entry in "$SYS_PCI_DRV"/*; do
                base="${entry##*/}"
                case "$base" in
                    [0-9a-fA-F]*:[0-9a-fA-F][0-9a-fA-F]:[0-9a-fA-F][0-9a-fA-F].[0-7])
                        has_bdf=1
                        break
                        ;;
                esac
            done
            [ "$has_bdf" -eq 0 ] && break
            sleep_step
            pcie_waited=$((pcie_waited + 1))
        done
        if [ "$has_bdf" -eq 1 ]; then
            die "PCIe EP still bound under $SYS_PCI_DRV after power off"
        fi
    fi
fi

log "Step 4: Checking refcnt == 0 and executing atomic rmmod && insmod"
if [ "$DRY_RUN" -eq 1 ]; then
    printf '[DRY-RUN] check %s == 0 && rmmod wlan_drv_gen4m_eap_6639 && insmod %s cn_6ghz_ext=%s cn_fw_domain_us=%s\n' \
        "$SYS_REFCNT" "$KO_PATH" "$CN_6GHZ_EXT" "$CN_FW_DOMAIN_US"
else
    if [ -d "$SYS_MOD_DIR" ]; then
        [ -r "$SYS_REFCNT" ] || die "Module loaded but refcnt unreadable: $SYS_REFCNT"
        refcnt_ok=0
        waited_steps=0
        max_steps=$((REFCNT_TIMEOUT_SEC * 5))
        while [ "$waited_steps" -le "$max_steps" ]; do
            cur_refcnt="$(tr -d '[:space:]' < "$SYS_REFCNT")"
            if [ "$cur_refcnt" = "0" ]; then
                refcnt_ok=1
                break
            fi
            sleep_step
            waited_steps=$((waited_steps + 1))
        done
        [ "$refcnt_ok" -eq 1 ] || die "Timeout waiting for refcnt == 0 (last refcnt=$cur_refcnt)"
        log "Verified refcnt == 0; swapping module"
        rmmod wlan_drv_gen4m_eap_6639 && \
            insmod "$KO_PATH" "cn_6ghz_ext=$CN_6GHZ_EXT" "cn_fw_domain_us=$CN_FW_DOMAIN_US"
    else
        log "Module not currently loaded; inserting $KO_PATH"
        insmod "$KO_PATH" "cn_6ghz_ext=$CN_6GHZ_EXT" "cn_fw_domain_us=$CN_FW_DOMAIN_US"
    fi
fi

log "Step 5: Re-pushing WIFI NVRAM, restoring tri-band $REGDOM, and applying 6GHz 320MHz"
if [ "$DRY_RUN" -eq 1 ]; then
    printf '[DRY-RUN] NV=%s (fallback %s); %s "$NV" %s && %s on --regdom %s && %s --ifname %s apply-6g-320 none && %s status\n' \
        "$NV_PRIMARY" "$NV_FALLBACK" "$WMT_NVRAM_PUSH" "$WMT_DEV" "$WLAN_CTL" "$REGDOM" "$MT6639_CTL" "$IFNAME" "$WLAN_CTL"
else
    NV_PATH=""
    if [ -f "$NV_PRIMARY" ]; then
        NV_PATH="$NV_PRIMARY"
    elif [ -f "$NV_FALLBACK" ]; then
        NV_PATH="$NV_FALLBACK"
        log "Primary NVRAM missing; using fallback: $NV_PATH"
    else
        die "Neither primary ($NV_PRIMARY) nor fallback ($NV_FALLBACK) WIFI NVRAM file exists"
    fi

    "$WMT_NVRAM_PUSH" "$NV_PATH" "$WMT_DEV"

    wlan_on_ok=0
    attempt=1
    while [ "$attempt" -le 3 ]; do
        if "$WLAN_CTL" on --regdom "$REGDOM" && [ -e "$SYS_PHY_PATH" ]; then
            wlan_on_ok=1
            break
        fi
        log "Attempt $attempt/3 waiting for $SYS_PHY_PATH; retrying"
        sleep 1
        attempt=$((attempt + 1))
    done
    [ "$wlan_on_ok" -eq 1 ] || die "Failed to bring up $IFNAME ($SYS_PHY_PATH) with regdom $REGDOM"

    "$MT6639_CTL" --ifname "$IFNAME" apply-6g-320 none
    if [ -f "$HOTSPOT_CONF" ]; then
        "$MT6639_CTL" heal-hotspot-conf "$HOTSPOT_CONF" || true
    fi
    "$WLAN_CTL" status
fi

if [ "$SKIP_SERVICES" -eq 0 ]; then
    log "Step 6: Restarting Wi-Fi services in boot order"
    run_step service_control start wifi_host
    run_step service_control start wpa_host
    run_step sleep 1
    run_step service_control start wifi_manager_service
fi

log "HOT_RELOAD_MT6639_OK (ko=$KO_PATH regdom=$REGDOM cn_6ghz_ext=$CN_6GHZ_EXT cn_fw_domain_us=$CN_FW_DOMAIN_US)"
exit 0
