from collections import defaultdict
from skidl import Pin, Part, Alias, SchLib, SKIDL, TEMPLATE

from skidl.pin import pin_types

SKIDL_lib_version = '0.0.1'

auracast_sub = SchLib(tool=SKIDL).add_parts(*[
        Part(**{ 'name':'Conn_02x02_Odd_Even', 'dest':TEMPLATE, 'tool':SKIDL, 'aliases':Alias({'Conn_02x02_Odd_Even'}), 'ref_prefix':'J', 'fplist':[''], 'footprint':'Connector_PinHeader_2.54mm:PinHeader_2x02_P2.54mm_Vertical', 'keywords':'connector', 'description':'Generic connector, double row, 02x02, odd/even pin numbering scheme (row 1 odd numbers, row 2 even numbers), script generated (kicad-library-utils/schlib/autogen/connector/)', 'datasheet':'', 'pins':[
            Pin(num='1',name='Pin_1',func=pin_types.PASSIVE,unit=1),
            Pin(num='2',name='Pin_2',func=pin_types.PASSIVE,unit=1),
            Pin(num='3',name='Pin_3',func=pin_types.PASSIVE,unit=1),
            Pin(num='4',name='Pin_4',func=pin_types.PASSIVE,unit=1)], 'unit_defs':[] }),
        Part(**{ 'name':'C', 'dest':TEMPLATE, 'tool':SKIDL, 'aliases':Alias({'C'}), 'ref_prefix':'C', 'fplist':[''], 'footprint':'Capacitor_SMD:C_0805_2012Metric', 'keywords':'cap capacitor', 'description':'Unpolarized capacitor', 'datasheet':'', 'pins':[
            Pin(num='1',func=pin_types.PASSIVE,unit=1),
            Pin(num='2',func=pin_types.PASSIVE,unit=1)], 'unit_defs':[] }),
        Part(**{ 'name':'HT7533-1', 'dest':TEMPLATE, 'tool':SKIDL, 'aliases':Alias({'HT7533-1'}), 'ref_prefix':'U', 'fplist':None, 'footprint':'Package_TO_SOT_SMD:SOT-89-3', 'keywords':None, 'description':'', 'datasheet':None, 'pins':[
            Pin(num='1',name='GND',func=pin_types.PASSIVE),
            Pin(num='2',name='VIN',func=pin_types.PASSIVE),
            Pin(num='3',name='VOUT',func=pin_types.PASSIVE)] }),
        Part(**{ 'name':'R', 'dest':TEMPLATE, 'tool':SKIDL, 'aliases':Alias({'R'}), 'ref_prefix':'R', 'fplist':[''], 'footprint':'Resistor_SMD:R_0402_1005Metric', 'keywords':'R res resistor', 'description':'Resistor', 'datasheet':'', 'pins':[
            Pin(num='1',func=pin_types.PASSIVE,unit=1),
            Pin(num='2',func=pin_types.PASSIVE,unit=1)], 'unit_defs':[] }),
        Part(**{ 'name':'nRF54L10-QFAA', 'dest':TEMPLATE, 'tool':SKIDL, 'aliases':Alias({'nRF54L10-QFAA'}), 'ref_prefix':'U', 'fplist':None, 'footprint':'AuracastSub:QFN-48-1EP_6x6mm_P0.4mm_EP4.6x4.6mm_ThermalVias_PasteGaps', 'keywords':None, 'description':'', 'datasheet':None, 'pins':[
            Pin(num='1',name='P1.00/XL1',func=pin_types.PASSIVE),
            Pin(num='2',name='P1.01/XL2',func=pin_types.PASSIVE),
            Pin(num='3',name='P1.02/NFC1',func=pin_types.PASSIVE),
            Pin(num='4',name='P1.03/NFC2',func=pin_types.PASSIVE),
            Pin(num='5',name='P1.04/AIN0',func=pin_types.PASSIVE),
            Pin(num='6',name='P1.05/AIN1',func=pin_types.PASSIVE),
            Pin(num='7',name='P1.06/AIN2',func=pin_types.PASSIVE),
            Pin(num='8',name='P1.07/AIN3',func=pin_types.PASSIVE),
            Pin(num='9',name='P1.08/EXTREF',func=pin_types.PASSIVE),
            Pin(num='10',name='VDD',func=pin_types.PASSIVE),
            Pin(num='11',name='P2.00',func=pin_types.PASSIVE),
            Pin(num='12',name='P2.01',func=pin_types.PASSIVE),
            Pin(num='13',name='P2.02',func=pin_types.PASSIVE),
            Pin(num='14',name='P2.03',func=pin_types.PASSIVE),
            Pin(num='15',name='P2.04',func=pin_types.PASSIVE),
            Pin(num='16',name='P2.05',func=pin_types.PASSIVE),
            Pin(num='17',name='P2.06',func=pin_types.PASSIVE),
            Pin(num='18',name='P2.07/SWO',func=pin_types.PASSIVE),
            Pin(num='19',name='P2.08',func=pin_types.PASSIVE),
            Pin(num='20',name='P2.09',func=pin_types.PASSIVE),
            Pin(num='21',name='P2.10',func=pin_types.PASSIVE),
            Pin(num='22',name='VDD',func=pin_types.PASSIVE),
            Pin(num='23',name='P0.00',func=pin_types.PASSIVE),
            Pin(num='24',name='P0.01',func=pin_types.PASSIVE),
            Pin(num='25',name='SWDIO',func=pin_types.PASSIVE),
            Pin(num='26',name='SWDCLK',func=pin_types.PASSIVE),
            Pin(num='27',name='P0.02',func=pin_types.PASSIVE),
            Pin(num='28',name='P0.03',func=pin_types.PASSIVE),
            Pin(num='29',name='P0.04',func=pin_types.PASSIVE),
            Pin(num='30',name='nRESET',func=pin_types.PASSIVE),
            Pin(num='31',name='ANT',func=pin_types.PASSIVE),
            Pin(num='32',name='VSS_PA',func=pin_types.PASSIVE),
            Pin(num='33',name='DECRF',func=pin_types.PASSIVE),
            Pin(num='34',name='XC1',func=pin_types.PASSIVE),
            Pin(num='35',name='XC2',func=pin_types.PASSIVE),
            Pin(num='36',name='VDD',func=pin_types.PASSIVE),
            Pin(num='37',name='P1.09',func=pin_types.PASSIVE),
            Pin(num='38',name='P1.10',func=pin_types.PASSIVE),
            Pin(num='39',name='P1.11/AIN4',func=pin_types.PASSIVE),
            Pin(num='40',name='P1.12/AIN5',func=pin_types.PASSIVE),
            Pin(num='41',name='P1.13/AIN6',func=pin_types.PASSIVE),
            Pin(num='42',name='P1.14/AIN7',func=pin_types.PASSIVE),
            Pin(num='43',name='DECA',func=pin_types.PASSIVE),
            Pin(num='44',name='VSS',func=pin_types.PASSIVE),
            Pin(num='45',name='DECD',func=pin_types.PASSIVE),
            Pin(num='46',name='DCC',func=pin_types.PASSIVE),
            Pin(num='47',name='VDD',func=pin_types.PASSIVE),
            Pin(num='48',name='VDD',func=pin_types.PASSIVE),
            Pin(num='49',name='EP',func=pin_types.PASSIVE)] }),
        Part(**{ 'name':'L', 'dest':TEMPLATE, 'tool':SKIDL, 'aliases':Alias({'L'}), 'ref_prefix':'L', 'fplist':[''], 'footprint':'Inductor_SMD:L_0603_1608Metric', 'keywords':'inductor choke coil reactor magnetic', 'description':'Inductor', 'datasheet':'', 'pins':[
            Pin(num='1',name='1',func=pin_types.PASSIVE,unit=1),
            Pin(num='2',name='2',func=pin_types.PASSIVE,unit=1)], 'unit_defs':[] }),
        Part(**{ 'name':'FerriteBead_Small', 'dest':TEMPLATE, 'tool':SKIDL, 'aliases':Alias({'FerriteBead_Small'}), 'ref_prefix':'FB', 'fplist':[''], 'footprint':'Inductor_SMD:L_0603_1608Metric', 'keywords':'L ferrite bead inductor filter', 'description':'Ferrite bead, small symbol', 'datasheet':'', 'pins':[
            Pin(num='1',func=pin_types.PASSIVE,unit=1),
            Pin(num='2',func=pin_types.PASSIVE,unit=1)], 'unit_defs':[] }),
        Part(**{ 'name':'Crystal_GND24', 'dest':TEMPLATE, 'tool':SKIDL, 'aliases':Alias({'Crystal_GND24'}), 'ref_prefix':'Y', 'fplist':[''], 'footprint':'Crystal:Crystal_SMD_2016-4Pin_2.0x1.6mm', 'keywords':'quartz ceramic resonator oscillator', 'description':'Four pin crystal, GND on pins 2 and 4', 'datasheet':'', 'pins':[
            Pin(num='1',name='1',func=pin_types.PASSIVE,unit=1),
            Pin(num='2',name='G',func=pin_types.PASSIVE,unit=1),
            Pin(num='3',name='3',func=pin_types.PASSIVE,unit=1),
            Pin(num='4',name='G',func=pin_types.PASSIVE,unit=1)], 'unit_defs':[] }),
        Part(**{ 'name':'Antenna_IFA', 'dest':TEMPLATE, 'tool':SKIDL, 'aliases':Alias({'Antenna_IFA'}), 'ref_prefix':'AE', 'fplist':None, 'footprint':'AuracastSub:IFA_SWRA117D_T6', 'keywords':None, 'description':'', 'datasheet':None, 'pins':[
            Pin(num='1',name='FEED',func=pin_types.PASSIVE),
            Pin(num='2',name='GND',func=pin_types.PASSIVE)] }),
        Part(**{ 'name':'Conn_01x05', 'dest':TEMPLATE, 'tool':SKIDL, 'aliases':Alias({'Conn_01x05'}), 'ref_prefix':'J', 'fplist':[''], 'footprint':'AuracastSub:PinHeader_1x05_P2.54mm_Lock', 'keywords':'connector', 'description':'Generic connector, single row, 01x05, script generated (kicad-library-utils/schlib/autogen/connector/)', 'datasheet':'', 'pins':[
            Pin(num='1',name='Pin_1',func=pin_types.PASSIVE,unit=1),
            Pin(num='2',name='Pin_2',func=pin_types.PASSIVE,unit=1),
            Pin(num='3',name='Pin_3',func=pin_types.PASSIVE,unit=1),
            Pin(num='4',name='Pin_4',func=pin_types.PASSIVE,unit=1),
            Pin(num='5',name='Pin_5',func=pin_types.PASSIVE,unit=1)], 'unit_defs':[] }),
        Part(**{ 'name':'LM358', 'dest':TEMPLATE, 'tool':SKIDL, 'aliases':Alias({'LM358'}), 'ref_prefix':'U', 'fplist':None, 'footprint':'Package_SO:SOIC-8_3.9x4.9mm_P1.27mm', 'keywords':None, 'description':'', 'datasheet':None, 'pins':[
            Pin(num='1',name='OUTA',func=pin_types.PASSIVE),
            Pin(num='2',name='INA-',func=pin_types.PASSIVE),
            Pin(num='3',name='INA+',func=pin_types.PASSIVE),
            Pin(num='4',name='GND',func=pin_types.PASSIVE),
            Pin(num='5',name='INB+',func=pin_types.PASSIVE),
            Pin(num='6',name='INB-',func=pin_types.PASSIVE),
            Pin(num='7',name='OUTB',func=pin_types.PASSIVE),
            Pin(num='8',name='VCC',func=pin_types.PASSIVE)] }),
        Part(**{ 'name':'LED', 'dest':TEMPLATE, 'tool':SKIDL, 'aliases':Alias({'LED'}), 'ref_prefix':'D', 'fplist':[''], 'footprint':'LED_SMD:LED_0603_1608Metric', 'keywords':'LED diode', 'description':'Light emitting diode', 'datasheet':'', 'pins':[
            Pin(num='1',name='K',func=pin_types.PASSIVE,unit=1),
            Pin(num='2',name='A',func=pin_types.PASSIVE,unit=1)], 'unit_defs':[] }),
        Part(**{ 'name':'MountingHole', 'dest':TEMPLATE, 'tool':SKIDL, 'aliases':Alias({'MountingHole'}), 'ref_prefix':'H', 'fplist':[''], 'footprint':'AuracastSub:MountingHole_3.4mm_M3', 'keywords':'mounting hole', 'description':'Mounting Hole without connection', 'datasheet':'' })])