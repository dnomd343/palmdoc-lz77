// This helper is built against the generator toolchain's vendored x/arch.
package main

import (
	"bytes"
	"encoding/binary"
	"encoding/hex"
	"encoding/json"
	"os"

	"golang.org/x/arch/arm/armasm"
	"golang.org/x/arch/arm64/arm64asm"
	"golang.org/x/arch/loong64/loong64asm"
	"golang.org/x/arch/ppc64/ppc64asm"
	"golang.org/x/arch/riscv64/riscv64asm"
	"golang.org/x/arch/s390x/s390xasm"
	"golang.org/x/arch/x86/x86asm"
)

type instruction struct {
	Bytes string `json:"bytes"`
	Text  string `json:"text"`
}

func noSymbol(uint64) (string, uint64) { return "", 0 }

func decode(arch string, data []byte) (size int, text string) {
	// Some valid native encodings have no Go mnemonic. Keep their words.
	defer func() {
		if recover() != nil {
			text = ""
		}
	}()
	switch arch {
	case "386", "amd64":
		mode := 64
		if arch == "386" {
			mode = 32
		}
		inst, err := x86asm.Decode(data, mode)
		if err == nil {
			size = inst.Len
			text = x86asm.GoSyntax(inst, 0, noSymbol)
		}
	case "arm":
		size = 4
		if inst, err := armasm.Decode(data, armasm.ModeARM); err == nil {
			text = armasm.GoSyntax(inst, 0, noSymbol, bytes.NewReader(data))
		}
	case "arm64":
		size = 4
		if inst, err := arm64asm.Decode(data); err == nil {
			text = arm64asm.GoSyntax(inst, 0, noSymbol, bytes.NewReader(data))
		}
	case "loong64":
		size = 4
		if inst, err := loong64asm.Decode(data); err == nil {
			text = loong64asm.GoSyntax(inst, 0, noSymbol)
		}
	case "ppc64le":
		size = 4
		if inst, err := ppc64asm.Decode(data, binary.LittleEndian); err == nil {
			size = inst.Len
			text = ppc64asm.GoSyntax(inst, 0, noSymbol)
		}
	case "riscv64":
		size = 4
		if inst, err := riscv64asm.Decode(data); err == nil {
			size = inst.Len
			text = riscv64asm.GoSyntax(inst, 0, noSymbol, bytes.NewReader(data))
		}
	case "s390x":
		size = [...]int{2, 4, 4, 6}[data[0]>>6]
		if inst, err := s390xasm.Decode(data); err == nil {
			text = s390xasm.GoSyntax(inst, 0, noSymbol)
		}
	}
	return
}

func main() {
	arch := os.Args[1]
	var input []string
	if err := json.NewDecoder(os.Stdin).Decode(&input); err != nil {
		panic(err)
	}
	result := make([][]instruction, len(input))
	for i, run := range input {
		data, err := hex.DecodeString(run)
		if err != nil {
			panic(err)
		}
		for len(data) > 0 {
			size, text := decode(arch, data)
			if size <= 0 || size > len(data) {
				size, text = len(data), ""
			}
			result[i] = append(result[i], instruction{hex.EncodeToString(data[:size]), text})
			data = data[size:]
		}
	}
	if err := json.NewEncoder(os.Stdout).Encode(result); err != nil {
		panic(err)
	}
}
