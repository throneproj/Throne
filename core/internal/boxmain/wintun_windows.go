//go:build windows

package boxmain

import (
	"crypto/md5"
	"encoding/binary"
	"errors"
	"strings"
	"time"
	"unsafe"

	"github.com/sagernet/sing-box/log"
	"golang.org/x/sys/windows"
)

const (
	wintunEnumerator     = "SWD"
	wintunDeviceIDPrefix = wintunEnumerator + `\Wintun\`

	dnStarted = 0x00000008

	// A Wintun adapter reports a problem while its owner is still bringing it up, for example
	// CM_PROB_NEED_CLASS_CONFIG right after the device is created. A leftover stays in a problem or
	// phantom state for good, so a device that is not started gets a second look before it is removed.
	wintunCreateGrace = time.Second
)

var (
	networkClassGUID = windows.GUID{
		Data1: 0x4d36e972,
		Data2: 0xe325,
		Data3: 0x11ce,
		Data4: [8]byte{0xbf, 0xc1, 0x08, 0x00, 0x2b, 0xe1, 0x03, 0x18},
	}

	errWintunDeviceNotFound = errors.New("wintun device not found")
)

type wintunDeviceState int

const (
	// wintunDeviceNone: no device instance with the derived ID exists.
	wintunDeviceNone wintunDeviceState = iota
	// wintunDeviceLive: the device is present, started and has no problem, so a live owner holds it.
	wintunDeviceLive
	// wintunDeviceLeftover: the instance exists but is not started and healthy, either because its
	// owner is gone (phantom) or because it carries a problem code.
	wintunDeviceLeftover
)

// A core that crashed, was killed or failed mid-start leaves its Wintun device instance behind, and the
// next start asks for the same instance again because the GUID is derived from the interface name.
// Wintun then waits fifteen seconds in WintunCreateAdapter and fails with "file already exists" or
// "file not found". Removing the leftover first lets the TUN inbound start immediately.
func cleanupStaleWintunAdapter(interfaceName string) {
	deviceID := wintunDeviceID(interfaceName)
	state, err := queryWintunDeviceState(deviceID)
	if err != nil {
		log.StdLogger().Warn("failed to query Wintun adapter ", interfaceName, ": ", err)
		return
	}
	if state != wintunDeviceLeftover {
		// Nothing there, or a started adapter that a live owner holds.
		return
	}
	// A device that is not started may belong to another process that is creating it right now.
	// Look again from scratch after a short grace; only what is still not started is a leftover.
	time.Sleep(wintunCreateGrace)
	state, err = queryWintunDeviceState(deviceID)
	if err != nil {
		log.StdLogger().Warn("failed to query Wintun adapter ", interfaceName, ": ", err)
		return
	}
	if state != wintunDeviceLeftover {
		// Gone in the meantime, or started up: leave it alone.
		return
	}
	removed, err := removeWintunDevice(deviceID)
	if err != nil {
		log.StdLogger().Warn("failed to remove stale Wintun adapter ", interfaceName, ": ", err)
		return
	}
	if removed {
		log.StdLogger().Info("removed stale Wintun adapter ", interfaceName)
	}
}

func classifyWintunDeviceStatus(status, problem uint32) wintunDeviceState {
	if status&dnStarted != 0 && problem == 0 {
		return wintunDeviceLive
	}
	return wintunDeviceLeftover
}

// queryWintunDeviceState looks the device instance up from scratch on every call; it never reuses a
// device node handle or a status read from an earlier call.
func queryWintunDeviceState(deviceID string) (wintunDeviceState, error) {
	var state wintunDeviceState
	err := withWintunDevice(deviceID, func(_ windows.DevInfo, deviceInfoData *windows.DevInfoData) error {
		var status, problem uint32
		err := windows.CM_Get_DevNode_Status(&status, &problem, deviceInfoData.DevInst, 0)
		if errors.Is(err, windows.CR_NO_SUCH_DEVNODE) {
			// Kept in the registry only: the device is not present, so its owner is gone.
			state = wintunDeviceLeftover
			return nil
		}
		if err != nil {
			return err
		}
		state = classifyWintunDeviceStatus(status, problem)
		return nil
	})
	if errors.Is(err, errWintunDeviceNotFound) {
		return wintunDeviceNone, nil
	}
	return state, err
}

// removeWintunDevice removes the device instance the same way Wintun removes an adapter on close.
func removeWintunDevice(deviceID string) (bool, error) {
	removed := false
	err := withWintunDevice(deviceID, func(deviceInfoSet windows.DevInfo, deviceInfoData *windows.DevInfoData) error {
		removeParams := windows.RemoveDeviceParams{
			ClassInstallHeader: *windows.MakeClassInstallHeader(windows.DIF_REMOVE),
			Scope:              windows.DI_REMOVEDEVICE_GLOBAL,
		}
		err := windows.SetupDiSetClassInstallParams(deviceInfoSet, deviceInfoData, &removeParams.ClassInstallHeader, uint32(unsafe.Sizeof(removeParams)))
		if err != nil {
			return err
		}
		err = windows.SetupDiCallClassInstaller(windows.DIF_REMOVE, deviceInfoSet, deviceInfoData)
		if err != nil {
			return err
		}
		removed = true
		return nil
	})
	if errors.Is(err, errWintunDeviceNotFound) {
		return false, nil
	}
	return removed, err
}

// withWintunDevice opens a fresh device information set and calls fn with the device instance that
// carries deviceID. It returns errWintunDeviceNotFound when no instance matches.
func withWintunDevice(deviceID string, fn func(deviceInfoSet windows.DevInfo, deviceInfoData *windows.DevInfoData) error) error {
	deviceInfoSet, err := windows.SetupDiGetClassDevsEx(&networkClassGUID, wintunEnumerator, 0, 0, 0, "")
	if err != nil {
		return err
	}
	defer windows.SetupDiDestroyDeviceInfoList(deviceInfoSet)
	for index := 0; ; index++ {
		deviceInfoData, err := windows.SetupDiEnumDeviceInfo(deviceInfoSet, index)
		if err != nil {
			if errors.Is(err, windows.ERROR_NO_MORE_ITEMS) {
				return errWintunDeviceNotFound
			}
			return err
		}
		instanceID, err := windows.SetupDiGetDeviceInstanceId(deviceInfoSet, deviceInfoData)
		if err != nil || !strings.EqualFold(instanceID, deviceID) {
			continue
		}
		return fn(deviceInfoSet, deviceInfoData)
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
