#!/bin/sh
# Ensure modem_dial/modem_util wrappers pass the exact final command to at().
set -eu

PACKAGE_DIR=$(CDPATH= cd "$(dirname "$0")/.." && pwd)
QMODEM_DIR="$PACKAGE_DIR/files/usr/share/qmodem"
GENERIC_FILE="$QMODEM_DIR/generic.sh"
FIBOCOM_FILE="$QMODEM_DIR/vendor/fibocom.sh"
observed=

at()
{
    observed_port=$1
    observed=$2
    export observed_port observed
}

. "$QMODEM_DIR/cmds/modem_util.sh"
. "$QMODEM_DIR/cmds/modem_dial.sh"
. "$QMODEM_DIR/cmds/fibocom.sh"

cmd_util_quimslot_query /dev/ttyUSB2
[ "$observed_port" = /dev/ttyUSB2 ]
[ "$observed" = 'AT+QUIMSLOT?' ]

cmd_dial_cpin_unlock /dev/ttyUSB3 1234
[ "$observed_port" = /dev/ttyUSB3 ]
[ "$observed" = 'AT+CPIN="1234"' ]

dynamic='AT+CGDCONT=3,"IPV4V6","internet"'
cmd_dial_command /dev/ttyUSB4 "$dynamic"
[ "$observed_port" = /dev/ttyUSB4 ]
[ "$observed" = "$dynamic" ]

cmd_dial_neoway_simcross_iccid /dev/ttyUSB5
[ "$observed" = 'AT+SIMCROSS=1,1;$MYCCID' ]

cmd_gtcurcar_query /dev/ttyUSB6
[ "$observed_port" = /dev/ttyUSB6 ]
[ "$observed" = 'AT+GTCURCAR?' ]

cmd_gtsenrdtemp_all /dev/ttyUSB1
[ "$observed_port" = /dev/ttyUSB1 ]
[ "$observed" = 'AT+GTSENRDTEMP=0' ]

get_function()
{
    awk -v name="$1" '
        $0 ~ "^" name "\\(\\)[[:space:]]*(\\{)?$" { capture = 1 }
        capture { print }
        capture && $0 == "}" { exit }
    ' "$2"
}

eval "$(get_function get_cgpaddr_ipv4 "$GENERIC_FILE")"
fm350_cgpaddr='+CGPADDR: 2,"10.3.4.136","0.0.0.0.0.0.0.0.24.141.77.91.197.17.80.76"'
[ "$(get_cgpaddr_ipv4 "$fm350_cgpaddr")" = '10.3.4.136' ]
[ -z "$(get_cgpaddr_ipv4 '+CGPADDR: 1,"0.0.0.0",""')" ]

eval "$(get_function fibocom_decode_cops_name "$FIBOCOM_FILE")"
eval "$(get_function fibocom_get_carrier "$FIBOCOM_FILE")"
platform=mediatek
at_port=/dev/ttyUSB6
cmd_gtcurcar_query() { printf '%s\n' '+GTCURCAR: 117,"China Telecom"'; }
cmd_cops_query() { printf '%s\n' '+COPS: 0,2,"garbled",7'; }
[ "$(fibocom_get_carrier)" = 'China Telecom' ]
cmd_gtcurcar_query() { :; }
[ "$(fibocom_get_carrier)" = 'garbled' ]

# FM350 sometimes returns the +COPS operator name as UTF-16BE hex.
[ "$(fibocom_decode_cops_name 4E2D56FD8054901A)" = '中国联通' ]
[ "$(fibocom_decode_cops_name 4E2D56FD79FB52A8)" = '中国移动' ]
[ "$(fibocom_decode_cops_name 4E2D56FD75354FE1)" = '中国电信' ]
[ "$(fibocom_decode_cops_name 'China Unicom')" = 'China Unicom' ]
[ "$(fibocom_decode_cops_name 46001)" = 46001 ]
[ -z "$(fibocom_decode_cops_name '')" ]

eval "$(get_function fibocom_gtact_params "$FIBOCOM_FILE")"
eval "$(get_function fibocom_uses_empty_gtact_fields "$FIBOCOM_FILE")"
eval "$(get_function fibocom_normalize_band_list "$FIBOCOM_FILE")"
eval "$(get_function fibocom_gtact_network_prefer_from_bands "$FIBOCOM_FILE")"
eval "$(get_function fibocom_gtact_lock_params "$FIBOCOM_FILE")"
eval "$(get_function fibocom_is_fm150 "$FIBOCOM_FILE")"
eval "$(get_function fibocom_is_fm350 "$FIBOCOM_FILE")"
platform=qualcomm
QMODEM_TESTCASE_MODEL=fm160-cn
band_class=NR
umts_bands='1,5,8'
lte_bands='101,105'
nr_bands='5041,5078'
ALL_LTE_CODES='101,103,105'
ALL_NR_CODES='5041,5075,5078'
GTACT_PARAM2=6
GTACT_PARAM3=3
[ "$(fibocom_gtact_lock_params)" = '17,,,101,105,5041,5078' ]
platform=mediatek
QMODEM_TESTCASE_MODEL=fm350-gl
[ "$(fibocom_gtact_lock_params)" = '17,6,6,5041,5078' ]
GTACT_PARAM1=14
[ "$(fibocom_gtact_lock_params)" = '14,6,6,5041,5078' ]
GTACT_PARAM1=20
[ "$(fibocom_gtact_lock_params)" = '20,6,6,5041,5078' ]
band_class=LTE
[ "$(fibocom_gtact_lock_params)" = '17,6,6,101,105,5041,5078' ]
band_class=NR
umts_bands=''
lte_bands=''
nr_bands='501,5078'
[ "$(fibocom_gtact_params 14 '501,5078')" = '14,6,3,501,5078' ]
umts_bands='1,5,8'
lte_bands='101,105'
nr_bands='5041,5078'
platform=qualcomm
QMODEM_TESTCASE_MODEL=fm150-ae
GTACT_PARAM1=20
# FM150 rejects mixed UMTS+LTE+NR GTACT lists; send only the selected RAT.
[ "$(fibocom_gtact_lock_params)" = '20,6,3,5041,5078' ]
nr_bands=''
[ "$(fibocom_gtact_lock_params)" = '20,6,3,0' ]
nr_bands='5041,5078' 
platform=unisoc
QMODEM_TESTCASE_MODEL=fm650-cn
[ "$(fibocom_gtact_lock_params)" = '20,6,3,1,5,8,101,105,5041,5078' ]

cmd_gtcelllock_query /dev/ttyUSB7
[ "$observed_port" = /dev/ttyUSB7 ]
[ "$observed" = 'AT+GTCELLLOCK?' ]

eval "$(get_function fibocom_is_uint "$FIBOCOM_FILE")"
eval "$(get_function fibocom_normalize_nr_band "$FIBOCOM_FILE")"
eval "$(get_function fibocom_is_fm350 "$FIBOCOM_FILE")"
eval "$(get_function lockcell_all "$FIBOCOM_FILE")"
cmd_gtcelllock_set() { printf '%s|%s\n' "$1" "$2"; }
qmodem_lockcell_boot_hook_clear() { :; }
qmodem_lockcell_boot_hook_sync() { :; }
at_port=/dev/ttyUSB7
config_section=modem1
rat=1
pci=347
arfcn=504990
band=41
scs=1
en_boot_hook=0
lockcell_all
# FM150 manual §9.1.19: AT+GTCELLLOCK=<mode>,<rat>,<type>,<earfcn>[,<PCI>]
[ "$res" = '/dev/ttyUSB7|1,1,0,504990,347' ]
rat=0
pci=221
arfcn=2452
band=
scs=
lockcell_all
[ "$res" = '/dev/ttyUSB7|1,0,0,2452,221' ]

# FM350 (MediaTek) cell locks use AT+EMMCHLCK; GTCELLLOCK is unsupported.
eval "$(get_function fibocom_emmchlck_cmd "$FIBOCOM_FILE")"
eval "$(get_function fibocom_trim_leading_zeros "$FIBOCOM_FILE")"
eval "$(get_function fibocom_nr_band_from_arfcn "$FIBOCOM_FILE")"
eval "$(get_function fibocom_hex_to_dec "$FIBOCOM_FILE")"
platform=mediatek
QMODEM_TESTCASE_MODEL=fm350-gl
fibocom_is_fm350
# +GTCCINFO prints ARFCN/PCI as decimal and TAC/cell id as bare hex.
[ "$(fibocom_hex_to_dec 620640)" = 620640 ]
[ "$(fibocom_hex_to_dec 900)" = 900 ]
[ "$(fibocom_hex_to_dec 78C300)" = 7914240 ]
[ "$(fibocom_hex_to_dec 0x10)" = 16 ]
[ "$(fibocom_trim_leading_zeros 036)" = 36 ]
eval "$(get_function get_bandwidth "$FIBOCOM_FILE")"
# FM350 bandwidth is in 0.2 MHz units: 500 = 100 MHz, 100 = 20 MHz.
[ "$(get_bandwidth NR 500)" = 100 ]
[ "$(get_bandwidth NR 100)" = 20 ]
[ "$(get_bandwidth LTE 100)" = 20 ]
[ "$(get_bandwidth LTE 50)" = 10 ]
eval "$(get_function fibocom_temp_from_millideg "$FIBOCOM_FILE")"
# MediaTek GTSENRDTEMP reports millidegrees; <10 C used to become 95 C.
[ "$(fibocom_temp_from_millideg 31070)" = 31.1 ]
[ "$(fibocom_temp_from_millideg 9500)" = 9.5 ]
[ "$(fibocom_temp_from_millideg 500)" = 0.5 ]
[ "$(fibocom_temp_from_millideg 0)" = 0 ]
[ "$(fibocom_temp_from_millideg 31)" = 31 ]
[ -z "$(fibocom_temp_from_millideg '')" ]
eval "$(get_function fibocom_mediatek_temp_raw "$FIBOCOM_FILE")"
eval "$(get_function get_temperature "$FIBOCOM_FILE")"
# FM350 GTSENRDTEMP=0: a raw value of 0 means the channel is unpopulated.
fm350_zero=$(printf '\r\n+GTSENRDTEMP: 1,0\r\n+GTSENRDTEMP: 10,0\r\nOK\r\n')
[ -z "$(fibocom_mediatek_temp_raw "$fm350_zero")" ]
fm350_all=$(printf '\r\n+GTSENRDTEMP: 1,31070\r\n+GTSENRDTEMP: 10,46066\r\nOK\r\n')
[ "$(fibocom_mediatek_temp_raw "$fm350_all")" = 31070 ]
fm350_partial=$(printf '\r\n+GTSENRDTEMP: 1,0\r\n+GTSENRDTEMP: 10,46066\r\n+GTSENRDTEMP: 15,39000\r\nOK\r\n')
[ "$(fibocom_mediatek_temp_raw "$fm350_partial")" = 46066 ]
deg=$(printf '\302\260')
added_temperature=
add_plain_info_entry() { if [ "$1" = temperature ]; then added_temperature=$2; fi; }
platform=mediatek
cmd_gtsenrdtemp_all() { printf '%s' "$fm350_zero"; }
cmd_mtsm() { printf '\r\n+CME ERROR: 100\r\n'; }
get_temperature
[ -z "$added_temperature" ]
cmd_gtsenrdtemp_all() { printf '%s' "$fm350_all"; }
get_temperature
[ "$added_temperature" = "31.1${deg}C" ]
cmd_gtsenrdtemp_all() { printf '%s' "$fm350_partial"; }
get_temperature
[ "$added_temperature" = "46.1${deg}C" ]
[ "$(fibocom_trim_leading_zeros 000)" = 0 ]
[ "$(fibocom_nr_band_from_arfcn 627264)" = 78 ]
[ "$(fibocom_nr_band_from_arfcn 633984)" = 78 ]
[ "$(fibocom_nr_band_from_arfcn 428910)" = 1 ]
[ "$(fibocom_nr_band_from_arfcn 504990)" = 41 ]
[ "$(fibocom_emmchlck_cmd 1 627264 161)" = 'AT+EMMCHLCK=1,11,0,627264,161,3' ]
[ "$(fibocom_emmchlck_cmd 1 620640 '')" = 'AT+EMMCHLCK=1,11,1,620640' ]
[ "$(fibocom_emmchlck_cmd 0 1650 162)" = 'AT+EMMCHLCK=1,7,0,1650,162' ]
cmd_emmchlck_set() { printf '%s|%s\n' "$1" "$2"; }
cmd_emmchlck_query() { printf '%s\n' '+EMMCHLCK: 0'; }
rat=1
pci=161
arfcn=627264
band=78
scs=1
en_boot_hook=0
lockcell_all
[ "$res" = '/dev/ttyUSB7|1,11,0,627264,161,3' ]
pci=
arfcn=
lockcell_all
[ "$res" = '/dev/ttyUSB7|0' ]
# Non-FM350 vendors keep the GTCELLLOCK path.
platform=qualcomm
QMODEM_TESTCASE_MODEL=fm150-ae
rat=1
pci=347
arfcn=504990
lockcell_all
[ "$res" = '/dev/ttyUSB7|1,1,0,504990,347' ]

echo 'core cmds tests passed'
