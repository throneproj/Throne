package xray

import (
	"bytes"
	"context"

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

// Closing a probe closes this feature too, which ends the probe's lifetime: its pending dials abort and its sockets close.
type probeLifetime context.CancelFunc

func (probeLifetime) Type() interface{} { return (*probeLifetime)(nil) }
func (probeLifetime) Start() error      { return nil }
func (l probeLifetime) Close() error {
	l()
	return nil
}

func createProbe(config string) (*core.Instance, error) {
	b, err := buildConfig(config)
	if err != nil {
		return nil, err
	}
	ctx, cancel := context.WithCancel(context.Background())
	instance, err := core.NewProbe(ctx, b)
	if err != nil {
		cancel()
		return nil, err
	}
	if err = instance.AddFeature(probeLifetime(cancel)); err != nil {
		cancel()
		_ = instance.Close()
		return nil, err
	}
	return instance, nil
}

// prepare runs between core.New and Start; an instance that fails either is closed.
func StartInstance(config string, prepare func(*core.Instance) error) (*core.Instance, error) {
	return startWith(CreateXrayInstance, config, prepare)
}

// For tests only: closing the instance also stops whatever it is still dialing, unlike StartInstance.
func StartProbe(config string, prepare func(*core.Instance) error) (*core.Instance, error) {
	return startWith(createProbe, config, prepare)
}

func startWith(create func(string) (*core.Instance, error), config string, prepare func(*core.Instance) error) (*core.Instance, error) {
	instance, err := create(config)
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

// Probes, as StartProbe; errs[i] is why configs[i] did not start. The caller must close the instances that did.
func StartProbes(configs []string, prepare func(*core.Instance) error) (instances []*core.Instance, errs []error) {
	instances = make([]*core.Instance, 0, len(configs))
	errs = make([]error, len(configs))
	for i, config := range configs {
		instance, err := StartProbe(config, prepare)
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
