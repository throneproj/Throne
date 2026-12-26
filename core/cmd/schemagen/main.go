// Run through script/gen_schema.sh so the build tags match the shipped core; the GUI bundles the output as res/schema/sing-box.json.
package main

import (
	"bytes"
	"context"
	"encoding/json"
	"flag"
	"log"
	"os"
	"reflect"

	"ThroneCore/internal/outline"
	box "github.com/sagernet/sing-box"
	"github.com/sagernet/sing-box/include"
	"github.com/sagernet/sing-box/option"
	"github.com/sagernet/sing-box/schema"
)

func main() {
	output := flag.String("o", "", "write to this file instead of stdout")
	indent := flag.Bool("indent", false, "keep the generated indentation")
	flag.Parse()

	ctx := box.Context(
		context.Background(),
		include.InboundRegistry(),
		outline.OutboundRegistry(),
		include.EndpointRegistry(),
		include.DNSTransportRegistry(),
		include.ServiceRegistry(),
		include.CertificateProviderRegistry(),
	)
	content, err := schema.Generate(ctx, reflect.TypeFor[option.Options]())
	if err != nil {
		log.Fatalln("generate schema:", err)
	}

	if !*indent {
		var compact bytes.Buffer
		if err = json.Compact(&compact, content); err != nil {
			log.Fatalln("compact schema:", err)
		}
		content = compact.Bytes()
	}

	if *output == "" {
		if _, err = os.Stdout.Write(content); err != nil {
			log.Fatalln("write schema:", err)
		}
		return
	}
	if err = os.WriteFile(*output, content, 0o644); err != nil {
		log.Fatalln("write schema:", err)
	}
}
