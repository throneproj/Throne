//go:build windows

package boxmain

import (
	"crypto/md5"
	"encoding/binary"
	"strings"
	"unsafe"

	"github.com/sagernet/sing-box/log"
	"golang.org/x/sys/windows"
)

const (
	wintunEnumerator     = "SWD"
	wintunDeviceIDPrefix = wintunEnumerator + `\Wintun\`

	dnStarted = 0x00000008
)

var networkClassGUID = windows.GUID{
	Data1: 0x4d36e972,
	Data2: 0xe325,
	Data3: 0x11ce,
	Data4: [8]byte{0xbf, 0xc1, 0x08, 0x00, 0x2b, 0xe1, 0x03, 0x18},
}

// A core that crashed, was killed or failed mid-start leaves its Wintun device instance behind, and the
// next start asks for the same instance again because the GUID is derived from the interface name.
// Wintun then waits fifteen seconds in WintunCreateAdapter and fails with "file already exists" or
// "file not found". Removing the leftover first lets the TUN inbound start immediately.
func cleanupStaleWintunAdapter(interfaceName string) {
	deviceID := wintunDeviceID(interfaceName)
	deviceInfoSet, err := windows.SetupDiGetClassDevsEx(&networkClassGUID, wintunEnumerator, 0, 0, 0, "")
	if err != nil {
		return
	}
	defer windows.SetupDiDestroyDeviceInfoList(deviceInfoSet)
	for index := 0; ; index++ {
		deviceInfoData, err := windows.SetupDiEnumDeviceInfo(deviceInfoSet, index)
		if err != nil {
			return
		}
		instanceID, err := windows.SetupDiGetDeviceInstanceId(deviceInfoSet, deviceInfoData)
		if err != nil || !strings.EqualFold(instanceID, deviceID) {
			continue
		}
		var status, problem uint32
		if err = windows.CM_Get_DevNode_Status(&status, &problem, deviceInfoData.DevInst, 0); err == nil && status&dnStarted != 0 && problem == 0 {
			// Started and healthy: a live box owns it, or sing-tun opens the existing adapter.
			return
		}
		removeParams := windows.RemoveDeviceParams{
			ClassInstallHeader: *windows.MakeClassInstallHeader(windows.DIF_REMOVE),
			Scope:              windows.DI_REMOVEDEVICE_GLOBAL,
		}
		err = windows.SetupDiSetClassInstallParams(deviceInfoSet, deviceInfoData, &removeParams.ClassInstallHeader, uint32(unsafe.Sizeof(removeParams)))
		if err != nil {
			log.StdLogger().Warn("failed to remove stale Wintun adapter ", interfaceName, ": ", err)
			return
		}
		err = windows.SetupDiCallClassInstaller(windows.DIF_REMOVE, deviceInfoSet, deviceInfoData)
		if err != nil {
			log.StdLogger().Warn("failed to remove stale Wintun adapter ", interfaceName, ": ", err)
			return
		}
		log.StdLogger().Info("removed stale Wintun adapter ", interfaceName)
		return
	}
}

// Same derivation as sing-tun's generateGUIDByDeviceName: md5("wintun" + name), first 16 bytes as a GUID.
func wintunDeviceID(interfaceName string) string {
	sum := md5.Sum([]byte("wintun" + interfaceName))
	guid := windows.GUID{
		Data1: binary.LittleEndian.Uint32(sum[0:4]),
		Data2: binary.LittleEndian.Uint16(sum[4:6]),
		Data3: binary.LittleEndian.Uint16(sum[6:8]),
		Data4: [8]byte(sum[8:16]),
	}
	return wintunDeviceIDPrefix + guid.String()
}
