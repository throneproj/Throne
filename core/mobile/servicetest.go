package mobile

import (
	"encoding/json"
	"time"

	"ThroneCore/internal/probe"
	"ThroneCore/internal/servicecheck"

	E "github.com/sagernet/sing/common/exceptions"
)

// Service test only: limits the run to these check ids.
func (r *TestRequest) AddServiceCheck(id string) {
	r.serviceOnly = append(r.serviceOnly, id)
}

// resultJSON carries ServiceTestResult's checks and ip_info, keyed like libcore.proto.
type ServiceTestHandler interface {
	OnResult(tag string, resultJSON string, err string)
	OnDone()
}

func serviceResultString(result servicecheck.Result) string {
	result.Checks, result.IPInfo = notNull(result.Checks), notNull(result.IPInfo)
	data, _ := json.Marshal(result)
	return string(data)
}

// Builds its own box for the request's outbounds; Instance.StartServiceTest checks through the running one.
func StartServiceTest(platform PlatformInterface, request *TestRequest, handler ServiceTestHandler) error {
	return startServiceTest(nil, platform, request, handler)
}

// The desktop's TestCurrent: checks the instance's "proxy" outbound (its default one with UseDefaultOutbound or when it
// has none) through the live box, whatever request.TestCurrent says; the core config and tag fields are ignored.
func (i *Instance) StartServiceTest(request *TestRequest, handler ServiceTestHandler) error {
	return startServiceTest(i, nil, request, handler)
}

func startServiceTest(current *Instance, platform PlatformInterface, request *TestRequest, handler ServiceTestHandler) error {
	if request == nil || handler == nil {
		return E.New("nil request or handler")
	}
	defs, err := servicecheck.ParseOrDefault(request.ServiceChecks)
	if err != nil {
		return E.Cause(err, "service checks")
	}
	options := servicecheck.Options{SkipIPInfo: request.SkipIPInfo}
	if len(request.serviceOnly) > 0 {
		options.Only = make(map[string]bool, len(request.serviceOnly))
		for _, id := range request.serviceOnly {
			options.Only[id] = true
		}
	}
	testCurrent := current != nil
	testCtx := probe.TestContext()
	if testCurrent {
		testCtx = probe.LiveInstance(testCtx)
	}
	env, err := prepareTestEnv(current, testCurrent, platform, request)
	if err != nil {
		return err
	}
	timeout := time.Duration(request.TimeoutMs) * time.Millisecond
	go func() {
		defer handler.OnDone()
		defer env.Close()
		newTestReporter(env.Tags, probe.ServiceReporter.Results,
			func(result *probe.ServiceTestResult) string { return result.Tag },
			func(result *probe.ServiceTestResult) {
				if result.Error != nil {
					handler.OnResult(result.Tag, "", errorString(result.Error))
					return
				}
				handler.OnResult(result.Tag, serviceResultString(result.Result), "")
			},
		).run(func() []*probe.ServiceTestResult {
			return probe.BatchServiceTest(testCtx, env.Box, env.Tags, int(request.MaxConcurrency), !testCurrent, defs, timeout, options)
		})
	}()
	return nil
}

type serviceCategoryJSON struct {
	ID   string `json:"id"`
	Name string `json:"name"`
	Icon string `json:"icon"`
}

type serviceCheckInfoJSON struct {
	ID       string `json:"id"`
	Name     string `json:"name"`
	Category string `json:"category"`
}

// ParseServiceChecks validates a definitions document ("" = the embedded default) and describes it as
// JSON {version, revision, categories:[{id,name,icon}], checks:[{id,name,category}]}.
func ParseServiceChecks(document string) (string, error) {
	defs, err := servicecheck.ParseOrDefault(document)
	if err != nil {
		return "", err
	}
	out := struct {
		Version    int                    `json:"version"`
		Revision   int64                  `json:"revision"`
		Categories []serviceCategoryJSON  `json:"categories"`
		Checks     []serviceCheckInfoJSON `json:"checks"`
	}{Version: defs.Version, Revision: defs.Revision}
	for _, c := range defs.Categories {
		out.Categories = append(out.Categories, serviceCategoryJSON{c.ID, c.Name, c.Icon})
	}
	for _, c := range defs.Checks {
		out.Checks = append(out.Checks, serviceCheckInfoJSON{c.ID, c.Name, c.Category})
	}
	data, err := json.Marshal(out)
	return string(data), err
}
