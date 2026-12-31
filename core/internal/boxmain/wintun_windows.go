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

	// An adapter that is still being created reports a problem too, but only briefly.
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
	wintunDeviceNone wintunDeviceState = iota
	wintunDeviceLive
	// Not present, or present but not started and healthy.
	wintunDeviceLeftover
)

// Wintun removes leftovers itself, but only after a create, so the first one after a crash waits 15 seconds and fails.
func cleanupStaleWintunAdapter(interfaceName string) {
	deviceID := wintunDeviceID(interfaceName)
	state, err := queryWintunDeviceState(deviceID)
	if err != nil {
		log.StdLogger().Warn("failed to query Wintun adapter ", interfaceName, ": ", err)
		return
	}
	if state != wintunDeviceLeftover {
		return
	}
	time.Sleep(wintunCreateGrace)
	state, err = queryWintunDeviceState(deviceID)
	if err != nil {
		log.StdLogger().Warn("failed to query Wintun adapter ", interfaceName, ": ", err)
		return
	}
	if state != wintunDeviceLeftover {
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

func queryWintunDeviceState(deviceID string) (wintunDeviceState, error) {
	var state wintunDeviceState
	err := withWintunDevice(deviceID, func(_ windows.DevInfo, deviceInfoData *windows.DevInfoData) error {
		var status, problem uint32
		err := windows.CM_Get_DevNode_Status(&status, &problem, deviceInfoData.DevInst, 0)
		if errors.Is(err, windows.CR_NO_SUCH_DEVNODE) {
			// Kept in the registry only, so its owner is gone.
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

// The same way Wintun removes an adapter on close.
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
