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

MOD_NAME="wlan_drv_gen4m_eap_6639"
KO_PATH="/data/local/tmp/wlan_drv_gen4m_eap_6639.ko"
ROLLBACK_KO=""
EXPECTED_SHA256=""
EXPECTED_ROLLBACK_SHA256=""
EXPECTED_SRCVERSION=""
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

# Stage tracking for deterministic failure rollback
STAGE_SERVICES_STOPPED=0
STAGE_WIFI_POWERED_OFF=0
STAGE_OLD_MOD_REMOVED=0
STAGE_NEW_MOD_LOADED=0
OLD_MOD_LOADED=0
OLD_CN_6GHZ_EXT="1"
OLD_CN_FW_DOMAIN_US="0"
OLD_SRCVERSION=""
TARGET_SRCVERSION=""
NV_PATH=""
IN_ROLLBACK=0

usage() {
    cat <<'EOF'
Usage: hot_reload_mt6639.sh [options]
  --ko <path>                 Path to signed wlan_drv_gen4m_eap_6639.ko (default: /data/local/tmp/wlan_drv_gen4m_eap_6639.ko)
  --rollback-ko <path>        Explicit backup .ko path used if staged rollback must restore the old module
  --expected-rollback-sha256 <hex> Verify sha256sum of rollback .ko before stopping services or unloading
  --expected-sha256 <hex>     Verify sha256sum of --ko before stopping services or unloading old module
  --expected-srcversion <hex> Verify loaded /sys/module/.../srcversion matches expected module identity
  --regdom <CC>               Regulatory domain for dijun_wlan_ctl on (default: CN)
  --ifname <name>             Primary Wi-Fi netdev name (default: wlan0)
  --cn-6ghz-ext <0|1>         Module param cn_6ghz_ext (default: 1)
  --cn-fw-domain-us <0|1>     Module param cn_fw_domain_us (default: 0)
  --refcnt-timeout-sec <sec>  Max wait for sysfs module refcnt == 0 (default: 15)
  --sysroot <dir>             Root prefix for /dev, /sys, /mnt, /data, /vendor (default: /)
  --bin-dir <dir>             Vendor binary dir (default: /vendor/bin)
  --skip-services             Skip stop/start of userspace Wi-Fi daemons
  --dry-run                   Print planned sequence without modifying state
  -h, --help                  Show this help message
EOF
}

log() {
    printf '[hot_reload_mt6639] %s\n' "$*"
}

warn() {
    printf '[hot_reload_mt6639][WARN] %s\n' "$*" >&2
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

norm_bool_param() {
    case "$1" in
        1|Y|y|true|TRUE) printf '1' ;;
        0|N|n|false|FALSE) printf '0' ;;
        *) printf '%s' "$1" ;;
    esac
}

read_trimmed_file() {
    if [ -r "$1" ]; then
        tr -d '[:space:]' < "$1"
    fi
}

is_valid_elf_ko() {
    ko_file="$1"
    [ -f "$ko_file" ] && [ -r "$ko_file" ] && [ -s "$ko_file" ] || return 1
    magic="$(od -An -tx1 -N4 "$ko_file" 2>/dev/null | tr -d '[:space:]' || true)"
    [ "$magic" = "7f454c46" ]
}

read_ko_modinfo_field() {
    ko_file="$1"
    field="$2"
    val=""
    if command -v modinfo >/dev/null 2>&1; then
        val="$(modinfo -F "$field" "$ko_file" 2>/dev/null | head -n 1 | tr -d '[:space:]' || true)"
        printf '%s' "$val"
        return 0
    fi
    case "$field" in
        name)
            val="$(LC_ALL=C tr '\0' '\n' < "$ko_file" 2>/dev/null | LC_ALL=C grep -aE '^name=[A-Za-z0-9_-]+$' | tail -n 1 | cut -d= -f2- | tr -d '[:space:]' || true)"
            ;;
        srcversion)
            val="$(LC_ALL=C tr '\0' '\n' < "$ko_file" 2>/dev/null | LC_ALL=C grep -aE '^srcversion=[0-9A-Za-z_.-]+$' | tail -n 1 | cut -d= -f2- | tr -d '[:space:]' || true)"
            ;;
        *)
            val="$(LC_ALL=C tr '\0' '\n' < "$ko_file" 2>/dev/null | LC_ALL=C grep -a "^${field}=" | tail -n 1 | cut -d= -f2- | tr -d '[:space:]' || true)"
            ;;
    esac
    printf '%s' "$val"
}

verify_ko_file_identity() {
    ko_file="$1"
    exp_name="$2"
    exp_srcver="$3"
    exp_sha="$4"

    is_valid_elf_ko "$ko_file" || return 1
    if [ -n "$exp_sha" ]; then
        set -- $(sha256sum "$ko_file" 2>/dev/null || true)
        act_sha="${1:-}"
        [ -n "$act_sha" ] && [ "$act_sha" = "$exp_sha" ] || return 1
    fi
    ko_name="$(read_ko_modinfo_field "$ko_file" name)"
    [ "$ko_name" = "$exp_name" ] || return 1
    ko_srcver="$(read_ko_modinfo_field "$ko_file" srcversion)"
    [ -n "$ko_srcver" ] || return 1
    if [ -n "$exp_srcver" ] && [ "$ko_srcver" != "$exp_srcver" ]; then
        return 1
    fi
    return 0
}

check_service_running() {
    svc_name="$1"
    state_file="${SYSROOT}/run/init.svc.${svc_name}"
    if [ -r "$state_file" ]; then
        cur_state="$(read_trimmed_file "$state_file")"
        if [ "$cur_state" != "running" ]; then
            warn "Service $svc_name state file reports '$cur_state' (expected 'running')"
            return 1
        fi
        return 0
    fi
    if [ -z "$SYSROOT" ] && command -v param >/dev/null 2>&1; then
        cur_state="$(param get "init.svc.${svc_name}" 2>/dev/null | tr -d '[:space:]' || true)"
        if [ "$cur_state" = "running" ]; then
            return 0
        fi
        warn "Service $svc_name param state reports '$cur_state' (expected 'running')"
        return 1
    fi
    warn "Service $svc_name state unverifiable (missing or unreadable $state_file)"
    return 1
}

start_and_verify_services() {
    service_control start wifi_host || return 1
    check_service_running wifi_host || return 1
    service_control start wpa_host || return 1
    check_service_running wpa_host || return 1
    sleep 1
    service_control start wifi_manager_service || return 1
    check_service_running wifi_manager_service || return 1
    return 0
}

power_off_and_wait_unbind() {
    if ! "$WLAN_CTL" off 2>/dev/null; then
        [ -e "$WMT_DEV" ] || return 1
        printf '0' > "$WMT_DEV" || return 1
    fi
    if [ -d "$SYS_PCI_DRV" ]; then
        pcie_waited=0
        max_pcie_steps=$((PCIE_TIMEOUT_SEC * 5))
        has_bdf=0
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
            warn "PCIe EP still bound under $SYS_PCI_DRV after power off"
            return 1
        fi
    fi
    return 0
}

wait_refcnt_zero() {
    [ -r "$SYS_REFCNT" ] || {
        warn "Module loaded but refcnt unreadable: $SYS_REFCNT"
        return 1
    }
    refcnt_ok=0
    waited_steps=0
    max_steps=$((REFCNT_TIMEOUT_SEC * 5))
    cur_refcnt="unknown"
    while [ "$waited_steps" -le "$max_steps" ]; do
        cur_refcnt="$(read_trimmed_file "$SYS_REFCNT")"
        if [ "$cur_refcnt" = "0" ]; then
            refcnt_ok=1
            break
        fi
        sleep_step
        waited_steps=$((waited_steps + 1))
    done
    if [ "$refcnt_ok" -ne 1 ]; then
        warn "Timeout waiting for refcnt == 0 (last refcnt=$cur_refcnt)"
        return 1
    fi
    return 0
}

verify_loaded_module_identity() {
    exp_srcver="$1"
    exp_6g="$2"
    exp_us="$3"

    if [ ! -d "$SYS_MOD_DIR" ]; then
        warn "Module sysfs dir missing after insmod: $SYS_MOD_DIR"
        return 1
    fi
    if [ -z "$exp_srcver" ]; then
        warn "Expected srcversion is empty; refusing unverified module identity"
        return 1
    fi
    if [ ! -r "$SYS_MOD_DIR/srcversion" ]; then
        warn "Loaded module srcversion unreadable: $SYS_MOD_DIR/srcversion"
        return 1
    fi
    act_srcver="$(read_trimmed_file "$SYS_MOD_DIR/srcversion")"
    if [ -z "$act_srcver" ] || [ "$act_srcver" != "$exp_srcver" ]; then
        warn "Loaded module srcversion mismatch: got='$act_srcver' expected='$exp_srcver'"
        return 1
    fi
    if [ ! -r "$SYS_MOD_DIR/parameters/cn_6ghz_ext" ]; then
        warn "Loaded module parameter unreadable: $SYS_MOD_DIR/parameters/cn_6ghz_ext"
        return 1
    fi
    act_6g="$(norm_bool_param "$(read_trimmed_file "$SYS_MOD_DIR/parameters/cn_6ghz_ext")")"
    if [ "$act_6g" != "$exp_6g" ]; then
        warn "Loaded module cn_6ghz_ext mismatch: got='$act_6g' expected='$exp_6g'"
        return 1
    fi
    if [ ! -r "$SYS_MOD_DIR/parameters/cn_fw_domain_us" ]; then
        warn "Loaded module parameter unreadable: $SYS_MOD_DIR/parameters/cn_fw_domain_us"
        return 1
    fi
    act_us="$(norm_bool_param "$(read_trimmed_file "$SYS_MOD_DIR/parameters/cn_fw_domain_us")")"
    if [ "$act_us" != "$exp_us" ]; then
        warn "Loaded module cn_fw_domain_us mismatch: got='$act_us' expected='$exp_us'"
        return 1
    fi
    return 0
}

bring_up_wifi_radio() {
    "$WMT_NVRAM_PUSH" "$NV_PATH" "$WMT_DEV" || return 1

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
    [ "$wlan_on_ok" -eq 1 ] || return 1
    return 0
}

rollback_and_die() {
    reason="$1"
    if [ "$IN_ROLLBACK" -eq 1 ]; then
        die "Nested rollback failure: $reason"
    fi
    IN_ROLLBACK=1
    set +e

    warn "Failure encountered ($reason); starting staged rollback"
    rb_fail=0

    if [ "$STAGE_NEW_MOD_LOADED" -eq 1 ]; then
        log "Rollback: unloading failed new module wlan_drv_gen4m_eap_6639"
        if ! power_off_and_wait_unbind; then
            warn "Rollback: power off before unloading new module reported error"
        fi
        if [ -d "$SYS_MOD_DIR" ]; then
            if wait_refcnt_zero && rmmod wlan_drv_gen4m_eap_6639; then
                STAGE_NEW_MOD_LOADED=0
            else
                warn "Rollback: failed to unload new module wlan_drv_gen4m_eap_6639"
                rb_fail=1
            fi
        else
            STAGE_NEW_MOD_LOADED=0
        fi
    fi

    if [ "$STAGE_OLD_MOD_REMOVED" -eq 1 ] && [ "$STAGE_NEW_MOD_LOADED" -eq 0 ]; then
        if [ -n "$ROLLBACK_KO" ] && [ -f "$ROLLBACK_KO" ] && [ -r "$ROLLBACK_KO" ] && [ -s "$ROLLBACK_KO" ]; then
            log "Rollback: restoring previous module $ROLLBACK_KO (cn_6ghz_ext=$OLD_CN_6GHZ_EXT cn_fw_domain_us=$OLD_CN_FW_DOMAIN_US)"
            if insmod "$ROLLBACK_KO" "cn_6ghz_ext=$OLD_CN_6GHZ_EXT" "cn_fw_domain_us=$OLD_CN_FW_DOMAIN_US" && \
               verify_loaded_module_identity "$OLD_SRCVERSION" "$OLD_CN_6GHZ_EXT" "$OLD_CN_FW_DOMAIN_US"; then
                STAGE_OLD_MOD_REMOVED=0
            else
                warn "Rollback: failed to restore previous module $ROLLBACK_KO"
                rb_fail=1
            fi
        else
            warn "Rollback: no backup .ko available to restore previous module"
            rb_fail=1
        fi
    fi

    if [ "$STAGE_WIFI_POWERED_OFF" -eq 1 ] && [ "$STAGE_OLD_MOD_REMOVED" -eq 0 ]; then
        log "Rollback: restoring NVRAM and Wi-Fi radio ($REGDOM)"
        if ! bring_up_wifi_radio; then
            warn "Rollback: failed to restore Wi-Fi radio ($IFNAME)"
            rb_fail=1
        fi
    fi

    if [ "$STAGE_SERVICES_STOPPED" -eq 1 ] && [ "$SKIP_SERVICES" -eq 0 ]; then
        log "Rollback: restarting original Wi-Fi services"
        if ! start_and_verify_services; then
            warn "Rollback: failed to restart Wi-Fi services cleanly"
            rb_fail=1
        fi
    fi

    if [ "$rb_fail" -eq 0 ]; then
        log "ROLLBACK_OK (restored prior module/radio/services)"
    else
        warn "ROLLBACK_PARTIAL (one or more rollback steps failed; manual inspection required)"
    fi
    die "$reason"
}

while [ "$#" -gt 0 ]; do
    case "$1" in
        --ko)
            [ "$#" -ge 2 ] || die "--ko requires a value"
            KO_PATH="$2"
            shift 2
            ;;
        --rollback-ko)
            [ "$#" -ge 2 ] || die "--rollback-ko requires a value"
            ROLLBACK_KO="$2"
            shift 2
            ;;
        --expected-rollback-sha256)
            [ "$#" -ge 2 ] || die "--expected-rollback-sha256 requires a value"
            EXPECTED_ROLLBACK_SHA256="$2"
            shift 2
            ;;
        --expected-sha256)
            [ "$#" -ge 2 ] || die "--expected-sha256 requires a value"
            EXPECTED_SHA256="$2"
            shift 2
            ;;
        --expected-srcversion)
            [ "$#" -ge 2 ] || die "--expected-srcversion requires a value"
            EXPECTED_SRCVERSION="$2"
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

case "$CN_6GHZ_EXT" in
    0|1) ;;
    *) die "Invalid --cn-6ghz-ext (expected 0 or 1): $CN_6GHZ_EXT" ;;
esac

case "$CN_FW_DOMAIN_US" in
    0|1) ;;
    *) die "Invalid --cn-fw-domain-us (expected 0 or 1): $CN_FW_DOMAIN_US" ;;
esac

case "$REGDOM" in
    [A-Z][A-Z]) ;;
    *) die "Invalid --regdom (expected 2 uppercase letters): $REGDOM" ;;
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

log "Step 1: Full preflight checks before stopping any service or unloading module"
is_valid_elf_ko "$KO_PATH" || die "Kernel module not found, unreadable, empty, or not ELF: $KO_PATH"

if [ -n "$EXPECTED_SHA256" ]; then
    set -- $(sha256sum "$KO_PATH")
    ACTUAL_SHA256="${1:-}"
    [ "$ACTUAL_SHA256" = "$EXPECTED_SHA256" ] || \
        die "SHA-256 mismatch for $KO_PATH: got=$ACTUAL_SHA256 expected=$EXPECTED_SHA256"
    log "SHA-256 verified: $ACTUAL_SHA256"
fi

TARGET_KO_NAME="$(read_ko_modinfo_field "$KO_PATH" name)"
[ "$TARGET_KO_NAME" = "$MOD_NAME" ] || \
    die "Target .ko module name mismatch or unreadable: got='$TARGET_KO_NAME' expected='$MOD_NAME' ($KO_PATH)"

TARGET_KO_SRCVER="$(read_ko_modinfo_field "$KO_PATH" srcversion)"
if [ -n "$EXPECTED_SRCVERSION" ]; then
    [ -n "$TARGET_KO_SRCVER" ] || die "Target .ko lacks readable srcversion metadata: $KO_PATH"
    [ "$TARGET_KO_SRCVER" = "$EXPECTED_SRCVERSION" ] || \
        die "Target .ko srcversion mismatch: got='$TARGET_KO_SRCVER' expected='$EXPECTED_SRCVERSION' ($KO_PATH)"
    TARGET_SRCVERSION="$EXPECTED_SRCVERSION"
else
    [ -n "$TARGET_KO_SRCVER" ] || die "Unable to read target srcversion from $KO_PATH; refusing unverified reload"
    TARGET_SRCVERSION="$TARGET_KO_SRCVER"
fi

if [ "$DRY_RUN" -eq 0 ]; then
    [ -x "$WLAN_CTL" ] || die "Required helper missing or not executable: $WLAN_CTL"
    [ -x "$WMT_NVRAM_PUSH" ] || die "Required helper missing or not executable: $WMT_NVRAM_PUSH"
    [ -x "$MT6639_CTL" ] || die "Required helper missing or not executable: $MT6639_CTL"
    command -v rmmod >/dev/null 2>&1 || die "Required command missing: rmmod"
    command -v insmod >/dev/null 2>&1 || die "Required command missing: insmod"
    if [ "$SKIP_SERVICES" -eq 0 ]; then
        command -v service_control >/dev/null 2>&1 || die "Required command missing: service_control"
    fi
    [ -e "$WMT_DEV" ] || die "Required device node missing before reload: $WMT_DEV"

    if [ -f "$NV_PRIMARY" ] && [ -s "$NV_PRIMARY" ]; then
        NV_PATH="$NV_PRIMARY"
    elif [ -f "$NV_FALLBACK" ] && [ -s "$NV_FALLBACK" ]; then
        NV_PATH="$NV_FALLBACK"
        log "Primary NVRAM missing; using fallback: $NV_PATH"
    else
        die "Neither primary ($NV_PRIMARY) nor fallback ($NV_FALLBACK) WIFI NVRAM file exists"
    fi

    if [ -d "$SYS_MOD_DIR" ]; then
        OLD_MOD_LOADED=1
        [ -r "$SYS_REFCNT" ] || die "Module loaded but refcnt unreadable: $SYS_REFCNT"
        [ -r "$SYS_MOD_DIR/srcversion" ] || die "Loaded module srcversion unreadable: $SYS_MOD_DIR/srcversion"
        OLD_SRCVERSION="$(read_trimmed_file "$SYS_MOD_DIR/srcversion")"
        [ -n "$OLD_SRCVERSION" ] || die "Loaded module srcversion empty: $SYS_MOD_DIR/srcversion"
        [ -r "$SYS_MOD_DIR/parameters/cn_6ghz_ext" ] || die "Loaded module parameter unreadable: $SYS_MOD_DIR/parameters/cn_6ghz_ext"
        OLD_CN_6GHZ_EXT="$(norm_bool_param "$(read_trimmed_file "$SYS_MOD_DIR/parameters/cn_6ghz_ext")")"
        case "$OLD_CN_6GHZ_EXT" in
            0|1) ;;
            *) die "Invalid loaded cn_6ghz_ext value: '$OLD_CN_6GHZ_EXT'" ;;
        esac
        [ -r "$SYS_MOD_DIR/parameters/cn_fw_domain_us" ] || die "Loaded module parameter unreadable: $SYS_MOD_DIR/parameters/cn_fw_domain_us"
        OLD_CN_FW_DOMAIN_US="$(norm_bool_param "$(read_trimmed_file "$SYS_MOD_DIR/parameters/cn_fw_domain_us")")"
        case "$OLD_CN_FW_DOMAIN_US" in
            0|1) ;;
            *) die "Invalid loaded cn_fw_domain_us value: '$OLD_CN_FW_DOMAIN_US'" ;;
        esac

        if [ -n "$ROLLBACK_KO" ]; then
            verify_ko_file_identity "$ROLLBACK_KO" "$MOD_NAME" "$OLD_SRCVERSION" "$EXPECTED_ROLLBACK_SHA256" || \
                die "Explicit --rollback-ko failed readability/ELF/identity check against loaded srcversion=$OLD_SRCVERSION: $ROLLBACK_KO"
        else
            for cand in "${SYSROOT}${FIRST_KMOD_COPY}" "${SYSROOT}${SECOND_KMOD_COPY}"; do
                if verify_ko_file_identity "$cand" "$MOD_NAME" "$OLD_SRCVERSION" "$EXPECTED_ROLLBACK_SHA256"; then
                    ROLLBACK_KO="$cand"
                    break
                fi
            done
            [ -n "$ROLLBACK_KO" ] || \
                die "Loaded module $MOD_NAME (srcversion=$OLD_SRCVERSION) has no verified rollback .ko backup under ${SYSROOT}${FIRST_KMOD_COPY} or ${SYSROOT}${SECOND_KMOD_COPY}; refusing to stop services or rmmod"
        fi
        log "Verified rollback backup .ko: $ROLLBACK_KO (name=$MOD_NAME srcversion=$OLD_SRCVERSION)"
    elif [ -n "$ROLLBACK_KO" ]; then
        verify_ko_file_identity "$ROLLBACK_KO" "$MOD_NAME" "" "$EXPECTED_ROLLBACK_SHA256" || \
            die "Explicit --rollback-ko failed readability/ELF/identity check: $ROLLBACK_KO"
    fi
fi

if [ "$SKIP_SERVICES" -eq 0 ]; then
    log "Step 2: Stopping Wi-Fi userspace services"
    if [ "$DRY_RUN" -eq 1 ]; then
        printf '[DRY-RUN] service_control stop wifi_manager_service; service_control stop wpa_host; service_control stop wifi_host; killall wpa_supplicant hostapd\n'
    else
        STAGE_SERVICES_STOPPED=1
        service_control stop wifi_manager_service || rollback_and_die "Failed to stop wifi_manager_service"
        service_control stop wpa_host || rollback_and_die "Failed to stop wpa_host"
        service_control stop wifi_host || rollback_and_die "Failed to stop wifi_host"
        killall wpa_supplicant hostapd 2>/dev/null || true
    fi
fi

log "Step 3: Powering off MT6639 Wi-Fi cleanly via $WLAN_CTL off / $WMT_DEV"
if [ "$DRY_RUN" -eq 1 ]; then
    printf '[DRY-RUN] %s off || printf 0 > %s\n' "$WLAN_CTL" "$WMT_DEV"
else
    STAGE_WIFI_POWERED_OFF=1
    if ! power_off_and_wait_unbind; then
        rollback_and_die "Failed to power off MT6639 or unbind PCIe EP under $SYS_PCI_DRV"
    fi
fi

log "Step 4: Checking refcnt == 0 and executing atomic rmmod && insmod"
if [ "$DRY_RUN" -eq 1 ]; then
    printf '[DRY-RUN] check %s == 0 && rmmod wlan_drv_gen4m_eap_6639 && insmod %s cn_6ghz_ext=%s cn_fw_domain_us=%s\n' \
        "$SYS_REFCNT" "$KO_PATH" "$CN_6GHZ_EXT" "$CN_FW_DOMAIN_US"
else
    if [ -d "$SYS_MOD_DIR" ]; then
        if [ "$OLD_MOD_LOADED" -ne 1 ] || [ -z "$OLD_SRCVERSION" ] || [ -z "$ROLLBACK_KO" ]; then
            rollback_and_die "TOCTOU state drift: $MOD_NAME appeared before unload without preflight-verified rollback backup; refusing rmmod"
        fi
        if [ ! -r "$SYS_MOD_DIR/srcversion" ]; then
            rollback_and_die "TOCTOU identity drift: loaded module srcversion unreadable before rmmod ($SYS_MOD_DIR/srcversion)"
        fi
        cur_srcver="$(read_trimmed_file "$SYS_MOD_DIR/srcversion")"
        if [ -z "$cur_srcver" ] || [ "$cur_srcver" != "$OLD_SRCVERSION" ]; then
            rollback_and_die "TOCTOU identity drift: live srcversion='$cur_srcver' != preflight '$OLD_SRCVERSION'; refusing rmmod"
        fi
        if [ ! -r "$SYS_MOD_DIR/parameters/cn_6ghz_ext" ] || [ ! -r "$SYS_MOD_DIR/parameters/cn_fw_domain_us" ]; then
            rollback_and_die "TOCTOU parameter drift: loaded module parameters unreadable before rmmod"
        fi
        cur_6g="$(norm_bool_param "$(read_trimmed_file "$SYS_MOD_DIR/parameters/cn_6ghz_ext")")"
        cur_us="$(norm_bool_param "$(read_trimmed_file "$SYS_MOD_DIR/parameters/cn_fw_domain_us")")"
        if [ "$cur_6g" != "$OLD_CN_6GHZ_EXT" ] || [ "$cur_us" != "$OLD_CN_FW_DOMAIN_US" ]; then
            rollback_and_die "TOCTOU parameter drift: live params=($cur_6g,$cur_us) != preflight ($OLD_CN_6GHZ_EXT,$OLD_CN_FW_DOMAIN_US); refusing rmmod"
        fi
        if ! verify_ko_file_identity "$ROLLBACK_KO" "$MOD_NAME" "$OLD_SRCVERSION" "$EXPECTED_ROLLBACK_SHA256"; then
            rollback_and_die "TOCTOU rollback backup drift: $ROLLBACK_KO no longer matches preflight identity ($OLD_SRCVERSION); refusing rmmod"
        fi
        wait_refcnt_zero || rollback_and_die "Timeout waiting for refcnt == 0"
        log "Verified refcnt == 0 and pre-unload TOCTOU state consistency; swapping module"
        rmmod wlan_drv_gen4m_eap_6639 || rollback_and_die "rmmod wlan_drv_gen4m_eap_6639 failed"
        STAGE_OLD_MOD_REMOVED=1
        insmod "$KO_PATH" "cn_6ghz_ext=$CN_6GHZ_EXT" "cn_fw_domain_us=$CN_FW_DOMAIN_US" || \
            rollback_and_die "insmod $KO_PATH failed"
        STAGE_NEW_MOD_LOADED=1
    else
        log "Module not currently loaded; inserting $KO_PATH"
        insmod "$KO_PATH" "cn_6ghz_ext=$CN_6GHZ_EXT" "cn_fw_domain_us=$CN_FW_DOMAIN_US" || \
            rollback_and_die "insmod $KO_PATH failed"
        STAGE_NEW_MOD_LOADED=1
    fi

    verify_loaded_module_identity "$TARGET_SRCVERSION" "$CN_6GHZ_EXT" "$CN_FW_DOMAIN_US" || \
        rollback_and_die "Loaded module identity/parameter verification failed"
fi

log "Step 5: Re-pushing WIFI NVRAM, restoring tri-band $REGDOM, and applying 6GHz 320MHz"
if [ "$DRY_RUN" -eq 1 ]; then
    printf '[DRY-RUN] NV=%s (fallback %s); %s "$NV" %s && %s on --regdom %s && %s --ifname %s apply-6g-320 none && %s status\n' \
        "$NV_PRIMARY" "$NV_FALLBACK" "$WMT_NVRAM_PUSH" "$WMT_DEV" "$WLAN_CTL" "$REGDOM" "$MT6639_CTL" "$IFNAME" "$WLAN_CTL"
else
    bring_up_wifi_radio || rollback_and_die "Failed to push NVRAM or bring up $IFNAME ($SYS_PHY_PATH) with regdom $REGDOM"
    "$MT6639_CTL" --ifname "$IFNAME" apply-6g-320 none || \
        rollback_and_die "Failed to apply 6GHz 320MHz via $MT6639_CTL"
    if [ -f "$HOTSPOT_CONF" ]; then
        "$MT6639_CTL" heal-hotspot-conf "$HOTSPOT_CONF" || warn "heal-hotspot-conf returned non-zero (non-fatal)"
    fi
    "$WLAN_CTL" status || rollback_and_die "Post-reload $WLAN_CTL status check failed"
fi

if [ "$SKIP_SERVICES" -eq 0 ]; then
    log "Step 6: Restarting Wi-Fi services in boot order and verifying state"
    if [ "$DRY_RUN" -eq 1 ]; then
        run_step service_control start wifi_host
        run_step service_control start wpa_host
        run_step sleep 1
        run_step service_control start wifi_manager_service
    else
        start_and_verify_services || rollback_and_die "Failed to restart and verify Wi-Fi services"
    fi
fi

log "HOT_RELOAD_MT6639_OK (ko=$KO_PATH regdom=$REGDOM cn_6ghz_ext=$CN_6GHZ_EXT cn_fw_domain_us=$CN_FW_DOMAIN_US)"
exit 0
