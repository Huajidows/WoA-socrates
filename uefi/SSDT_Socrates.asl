/*
 * Intel ACPI Component Architecture
 * AML/ASL+ Disassembler version 20230628 (64-bit version)
 * Copyright (c) 2000 - 2023 Intel Corporation
 * 
 * Disassembling to symbolic ASL+ operators
 *
 * Disassembly of Platforms/Xiaomi/shengPkg/AcpiTables/SSDT_Sheng.aml, Sat Nov 28 01:59:51 2026
 *
 * Original Table Header:
 *     Signature        "SSDT"
 *     Length           0x000002EE (750)
 *     Revision         0x02
 *     Checksum         0x80
 *     OEM ID           "XIAOMI"
 *     OEM Table ID     "SHENGWIN"
 *     OEM Revision     0x00000003 (3)
 *     Compiler ID      "INTL"
 *     Compiler Version 0x20230628 (539166248)
 */
DefinitionBlock ("", "SSDT", 2, "XIAOMI", "SHENGWIN", 0x00000003)
{
    Scope (\_SB)
    {
        Device (GPU0)
        {
            Name (_HID, "QCOM0740")
            Name (_S0W, 0x03)  // _HID: Hardware ID
            Name (_CID, "SHENG0740")  // _CID: Compatible ID
            Name (_UID, Zero)  // _UID: Unique ID
            Name (_CCA, Zero)  // _CCA: Cache Coherency Attribute
            Method (_STA, 0, NotSerialized)  // _STA: Status
            {
                Return (0x0F)
            }

            Name (_CRS, ResourceTemplate ()  // _CRS: Current Resource Settings
            {
                Memory32Fixed (ReadWrite,
                    0x03D00000,         // Address Base
                    0x00040000,         // Address Length
                    )
                Memory32Fixed (ReadWrite,
                    0x03D6A000,         // Address Base
                    0x00016000,         // Address Length
                    )
                Memory32Fixed (ReadWrite,
                    0x03D90000,         // Address Base
                    0x0000A000,         // Address Length
                    )
                Memory32Fixed (ReadWrite,
                    0x03DA0000,         // Address Base
                    0x00040000,         // Address Length
                    )
                Memory32Fixed (ReadWrite,
                    0x0AE00000,         // Address Base (MDSS + DPU9 + DP0 0xAE90000 + DSI0 0xAE94000)
                    0x000B0000,         // Address Length
                    )
                Memory32Fixed (ReadWrite,
                    0x0AF00000,         // Address Base
                    0x00020000,         // Address Length
                    )
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive, ,, )
                {
                    0x0000014C,
                }
            })
        }

        Device (PERF)
        {
            Name (_HID, "SHNG0001")
            Name (_S0W, 0x04)  // _HID: Hardware ID
            Name (_UID, Zero)  // _UID: Unique ID
            Method (_STA, 0, NotSerialized)  // _STA: Status
            {
                Return (0x0F)
            }

            Name (_CRS, ResourceTemplate ()  // _CRS: Current Resource Settings
            {
                Memory32Fixed (ReadWrite,
                    0x17D90000,         // Address Base
                    0x00004000,         // Address Length
                    )
                Memory32Fixed (ReadWrite,
                    0x0C271000,         // Address Base
                    0x00003000,         // Address Length
                    )
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive, ,, )
                {
                    0x0000021A,
                    0x0000021B,
                    0x0000021C,
                }
            })
        }

        Device (TPL0)
        {
            Name (_HID, "GDIX9916")
            Name (_S0W, 0x04)  // Goodix GT9916 (Berlin-D) SPI Touchscreen on Redmi K60 Pro (socrates)
            Name (_UID, Zero)  // _UID: Unique ID
            Method (_STA, 0, NotSerialized)  // _STA: Status
            {
                Return (0x0F)
            }

            Name (_CRS, ResourceTemplate ()  // _CRS: Current Resource Settings
            {
                Memory32Fixed (ReadWrite,
                    0x00A90000,         // Address Base (QUP1 SE4 / spi4)
                    0x00004000,         // Address Length
                    )
                Interrupt (ResourceConsumer, Level, ActiveHigh, Shared, ,, )
                {
                    0x000000F0,         // TLMM summary GPIO 25 touch IRQ (GIC_SPI 208 + 32 = 240)
                }
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive, ,, )
                {
                    0x00000185,         // QUP1 SE4 (spi4@0xa90000) GIC_SPI 357 + 32 = 389 (sm8550.dtsi)
                }
            })
        }

        Device (KBD0)
        {
            Name (_HID, "NANO8030")  // _HID: Hardware ID
            Name (_UID, Zero)  // _UID: Unique ID
            Name (_S0W, 0x04)  // Disabled on socrates (tablet POGO keyboard absent)
            Method (_STA, 0, NotSerialized)  // _STA: Status
            {
                Return (Zero)
            }

            Name (_CRS, ResourceTemplate ()  // _CRS: Current Resource Settings
            {
                Memory32Fixed (ReadWrite,
                    0x00884000,         // Address Base
                    0x00004000,         // Address Length
                    )
                Interrupt (ResourceConsumer, Level, ActiveHigh, Shared, ,, )
                {
                    0x000000F0,
                }
            })
        }

        Device (WCN0)
        {
            Name (_HID, "QCOM7850")
            Name (_S0W, 0x03)  // _HID: Hardware ID
            Name (_UID, Zero)  // _UID: Unique ID
            Method (_STA, 0, NotSerialized)  // _STA: Status (disabled: native PCI0 + qcwlanhmt8380 owns WCN7850)
            {
                Return (Zero)
            }
        }

        Device (RES0)
        {
            Name (_HID, EisaId ("PNP0C02"))  // PCIe0 DBI+ATU+ECAM window reservation (0x60000000..0x601FFFFF)
            Name (_UID, 0x50)
            Name (_CRS, ResourceTemplate ()
            {
                Memory32Fixed (ReadWrite, 0x60000000, 0x00200000)
            })
        }

        Device (PCI0)
        {
            Name (_HID, EisaId ("PNP0A08"))  // PCI Express Root Bridge
            Name (_CID, EisaId ("PNP0A03"))  // PCI Root Bridge
            Name (_UID, Zero)
            Name (_SEG, Zero)
            Name (_BBN, One)                 // Bus 1 only (WCN7850 01:00.0 directly)
            Name (_CCA, One)                 // Hardware-coherent DMA via SM8550 apps_smmu G735 M=0 coherent override

            Method (_STA, 0, NotSerialized)
            {
                Return (0x0F)
            }

            Name (_PRT, Package (0x04)
            {
                // sm8550.dtsi pcie0 interrupt-map: SPI 149..152 -> GSIV 181..184 (0xB5..0xB8)
                Package (0x04) { 0x0000FFFF, 0x00, Zero, 0x000000B5 },
                Package (0x04) { 0x0000FFFF, 0x01, Zero, 0x000000B6 },
                Package (0x04) { 0x0000FFFF, 0x02, Zero, 0x000000B7 },
                Package (0x04) { 0x0000FFFF, 0x03, Zero, 0x000000B8 }
            })

            Name (_CRS, ResourceTemplate ()
            {
                WordBusNumber (ResourceProducer, MinFixed, MaxFixed, PosDecode,
                    0x0000,             // Granularity
                    0x0001,             // Range Minimum (Bus 1)
                    0x0001,             // Range Maximum (Bus 1)
                    0x0000,             // Translation Offset
                    0x0001,             // Length (1 bus)
                    ,, )
                DWordMemory (ResourceProducer, PosDecode, MinFixed, MaxFixed, NonCacheable, ReadWrite,
                    0x00000000,         // Granularity
                    0x60300000,         // Range Minimum (sm8550.dtsi pcie0 MEM)
                    0x63FFFFFF,         // Range Maximum
                    0x00000000,         // Translation Offset
                    0x03D00000,         // Length (61 MiB)
                    ,, , AddressRangeMemory, TypeStatic)
            })

            Method (_OSC, 4, NotSerialized)
            {
                CreateDWordField (Arg3, Zero, CDW1)
                If ((Arg0 == ToUUID ("33db4d5b-1ff7-401c-9657-7441c03dd766")))
                {
                    If ((Arg1 != One))
                    {
                        CDW1 |= 0x08
                    }
                    Else
                    {
                        CreateDWordField (Arg3, 0x08, CDW3)
                        If (((CDW3 & 0xFFFFFFFB) != Zero))
                        {
                            CDW3 &= 0x04
                            CDW1 |= 0x10
                        }
                    }
                }
                Else
                {
                    CDW1 |= 0x04
                }
                Return (Arg3)
            }

            Method (_DSM, 4, Serialized)
            {
                If ((Arg0 == ToUUID ("e5c937d0-3553-4d7a-9117-ea4d19c3434d")))
                {
                    If ((Arg2 == Zero)) { Return (Buffer () { 0x21 }) }
                    If ((Arg2 == 0x05)) { Return (One) }
                }
                Return (Buffer () { Zero })
            }
        }

        Device (AUD0)
        {
            Name (_HID, "SHNG0002")
            Name (_S0W, 0x04)  // Enabled for socrates ADSP PIL + PMIC GLink Battmgr
            Name (_UID, Zero)  // _UID: Unique ID
            Method (_STA, 0, NotSerialized)  // _STA: Status
            {
                Return (0x0F)
            }

            Name (_CRS, ResourceTemplate ()  // _CRS: Current Resource Settings
            {
                Interrupt (ResourceConsumer, Level, ActiveHigh, Shared, ,, )
                {
                    0x00000105,         // IPCC APSS->ADSP GIC_SPI 229 (GSIV 261, non-wake)
                }
            })
        }

        Device (PWR0)
        {
            Name (_HID, "SHNG0003")
            Name (_S0W, 0x03)  // Enabled for socrates BM5K Battery (ADSP PMIC GLink)
            Name (_UID, Zero)  // _UID: Unique ID
            Method (_STA, 0, NotSerialized)  // _STA: Status
            {
                Return (0x0F)
            }
        }

        Device (SNS0)
        {
            Name (_HID, "SHNG0004")  // Disabled for socrates Wave 1
            Name (_UID, Zero)  // _UID: Unique ID
            Name (_S0W, 0x03)  // _S0W: S0 Device Wake State (Hall lid cover)
            Method (_STA, 0, NotSerialized)  // _STA: Status
            {
                Return (Zero)
            }

            Name (_CRS, ResourceTemplate ()  // _CRS: Current Resource Settings
            {
                Memory32Fixed (ReadWrite,
                    0x00408000,         // IPCC Mailbox Base
                    0x00001000,         // IPCC Mailbox Length
                    )
                Interrupt (ResourceConsumer, Level, ActiveHigh, SharedAndWake, ,, )
                {
                    0x000000F0,         // TLMM shared GPIO IRQ (Hall GPIO 171/172 wake)
                }
                Interrupt (ResourceConsumer, Level, ActiveHigh, Shared, ,, )
                {
                    0x00000105,         // IPCC APSS->ADSP GIC_SPI 229 (GSIV 261, non-wake)
                }
            })
        }

        Device (VID0)
        {
            Name (_HID, "SHNG0008")
            Name (_S0W, 0x04)  // Disabled for socrates Wave 1
            Name (_UID, Zero)
            Name (_CCA, Zero)
            Method (_STA, 0, NotSerialized) { Return (0x0F) }
            Name (_CRS, ResourceTemplate ()
            {
                Memory32Fixed (ReadWrite,
                    0x0AA00000,         // Iris v3 Core MMIO
                    0x000F0000,
                    )
                Memory32Fixed (ReadWrite,
                    0x0AAF0000,         // VIDEO_CC Clock/GDSC Controller
                    0x00010000,
                    )
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive, ,, )
                {
                    0x000000CE,         // GIC_SPI 174 (GSIV 206)
                }
            })
        }

        Device (CAM0)
        {
            Name (_HID, "SHNG0005")
            Name (_S0W, 0x04)  // Disabled for socrates Wave 1
            Name (_UID, Zero)  // _UID: Unique ID
            Method (_STA, 0, NotSerialized)  // _STA: Status
            {
                Return (Zero)
            }

            Name (_CRS, ResourceTemplate ()  // _CRS: Current Resource Settings
            {
                Memory32Fixed (ReadWrite,
                    0x0AC00000,         // CAMSS + CCI + CSID + VFE + CSIPHY
                    0x00100000,
                    )
                Memory32Fixed (ReadWrite,
                    0x0ADE0000,         // CAM_CC
                    0x00020000,
                    )
                Interrupt (ResourceConsumer, Edge, ActiveHigh, Exclusive, ,, )
                {
                    0x0000027D,         // CSID_LITE0 (GIC_SPI 605 + 32 = 637)
                    0x00000198,         // CSID_LITE1 (GIC_SPI 376 + 32 = 408)
                    0x000001CA,         // CCI0       (GIC_SPI 426 + 32 = 458)
                    0x000001CB,         // CCI1       (GIC_SPI 427 + 32 = 459)
                }
            })
        }

        Device (USB1)
        {
            Name (_HID, "SHNG0006")
            Name (_S0W, 0x03)  // _HID: Hardware ID
            Name (_UID, Zero)  // _UID: Unique ID
            Method (_STA, 0, NotSerialized)  // _STA: Status
            {
                Return (0x0F)
            }
        }

        Device (BTH0)
        {
            Name (_HID, "QCOM85B0")
            Name (_S0W, 0x03)
            Name (_UID, Zero)
            Method (_STA, 0, NotSerialized) { Return (0x0F) }
            Name (_CRS, ResourceTemplate ()
            {
                Memory32Fixed (ReadWrite, 0x00898000, 0x00004000)
                Memory32Fixed (ReadWrite, 0x008C0000, 0x00002000)
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive, ,, )
                {
                    0x000001ED,         // QUP2 SE6 (UART14) GIC_SPI 461 + 32 = 493 (0x1ED, sm8550.dtsi)
                }
            })
        }

        Device (KEY0)
        {
            Name (_HID, "SHNG0007")
            Name (_UID, Zero)
            Name (_S0W, 0x03)
            Method (_STA, 0, NotSerialized) { Return (0x0F) }
            Name (_CRS, ResourceTemplate ()
            {
                Interrupt (ResourceConsumer, Level, ActiveHigh, ExclusiveAndWake, ,, )
                {
                    0x00000201,
                }
            })
        }

        Device (WIRQ)
        {
            Name (_HID, "SHNG0009")  // Disabled: MADT GIC_MSI_FRAME(13) at 0x17110000 natively owns SPIs 800..831
            Name (_UID, Zero)
            Method (_STA, 0, NotSerialized) { Return (Zero) }
        }
    }
}
