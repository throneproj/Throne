package xray

import (
	"bytes"

	"github.com/xtls/xray-core/core"
	"github.com/xtls/xray-core/infra/conf/serial"
)

func CreateXrayInstance(config string) (*core.Instance, error) {
	b, err := buildConfig(config)
	if err != nil {
		return nil, err
	}
	return core.New(b)
}

func buildConfig(config string) (*core.Config, error) {
	conf, err := serial.DecodeJSONConfig(bytes.NewReader([]byte(config)))
	if err != nil {
		return nil, err
	}
	return conf.Build()
}

// prepare runs between core.New and Start; an instance that fails either is closed.
func StartInstance(config string, prepare func(*core.Instance) error) (*core.Instance, error) {
	instance, err := CreateXrayInstance(config)
	if err != nil {
		return nil, err
	}
	if err = prepare(instance); err != nil {
		_ = instance.Close()
		return nil, err
	}
	if err = instance.Start(); err != nil {
		_ = instance.Close()
		return nil, err
	}
	return instance, nil
}

// errs[i] is why configs[i] did not start. The caller must close the instances that did.
func StartInstances(configs []string, prepare func(*core.Instance) error) (instances []*core.Instance, errs []error) {
	instances = make([]*core.Instance, 0, len(configs))
	errs = make([]error, len(configs))
	for i, config := range configs {
		instance, err := StartInstance(config, prepare)
		if err != nil {
			errs[i] = err
			continue
		}
		instances = append(instances, instance)
	}
	return instances, errs
}

func CloseInstances(instances []*core.Instance) {
	for _, instance := range instances {
		_ = instance.Close()
	}
}

// RestartInstance starts a fresh instance from config in place of running and returns whichever one serves afterwards.
// Where listeners share ports the new one binds next to the old, which closes only once its replacement is up, so no
// dial meets a closed port and a failed start leaves the old one serving; elsewhere the old one frees its ports first.
func RestartInstance(running *core.Instance, config string, prepare func(*core.Instance) error) (*core.Instance, error) {
	next, err := CreateXrayInstance(config)
	if err != nil {
		return running, err
	}
	if prepare != nil {
		if err = prepare(next); err != nil {
			_ = next.Close()
			return running, err
		}
	}
	if !listenersSharePorts && running != nil {
		_ = running.Close()
		running = nil
	}
	if err = next.Start(); err != nil {
		_ = next.Close()
		return running, err
	}
	if running != nil {
		_ = running.Close()
	}
	return next, nil
}

// Stops short of core.New on purpose: bulk validation runs concurrently while a live Xray instance is up.
func CheckXrayConfig(config string) error {
	_, err := buildConfig(config)
	return err
}
