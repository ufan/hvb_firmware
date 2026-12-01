# JW LVB Datasheets

Downloaded for parts identified from `../bom.csv` and `../schematic.pdf`.

## Downloaded

| Part / family | Local file | Source |
| --- | --- | --- |
| `STM32F103ZET6` / `STM32F103xC/D/E` | `STM32F103xCDE_ST_radiolocman.pdf` | https://www.rlocman.es/rs.php?u=https%3A%2F%2Fwww.rlocman.ru%2Fi%2FFile%2F2019%2F08%2F14%2Fstm32f103rc.pdf |
| `LD60-23B12R2` | `LD60-23BxxR2_Mornsun.pdf` | https://www.mornsun-power.com/public/uploads/pdf/LD60-23BxxR2.pdf |
| `LD05-23B05R2` | `LD05-23BxxR2_Mornsun.pdf` | https://www.mornsun-power.com/public/uploads/pdf/LD05-23BxxR2.pdf |
| `NSI1312D-DSPR` | `NSI1312_NOVOSENSE.pdf` | https://www.novosns.com/en/datasheet/NSI1312S-DSPR/NSI1312.pdf |
| `20A-ACS712` | `ACS712_Allegro.pdf` | https://www.allegromicro.com/-/media/files/datasheets/acs712-datasheet.ashx |
| `RS8412XK` | `RS841X_Runic.pdf` | https://www.run-ic.com/upload/goods/20230323/202303231415435300.pdf |
| `TLP291` | `TLP291_Toshiba.pdf` | https://www.farnell.com/datasheets/3622562.pdf |
| `SPX1117M3-L-5-0/TR`, `SPX1117M3-L-3-3/TR` | `SPX1117_MaxLinear.pdf` | https://www.maxlinear.com/ds/spx1117.pdf |
| `RSM3485CHT` | `RSM3485CHT_Taisko_CN.pdf` | https://file1.elecfans.com/web2/M00/C2/97/wKgaomXeVqCASs9nAAreDnNwV58466.pdf |
| `307H-1AH-F-C-DC12V` | `307H-1AH_SongChuan.pdf` | https://docs.rs-online.com/f5a8/0900766b80efeb69.pdf |
| `SS8050LT1` | `SS8050_onsemi.pdf` | https://www.onsemi.com/download/data-sheet/pdf/ss8050-d.pdf |
| `FR107` | `FR107_Farnell.pdf` | https://www.farnell.com/datasheets/314724.pdf |
| `BAV99` | `BAV99_Vishay.pdf` | https://www.vishay.com/doc/?86378= |
| `SMC24` | `SMC24_Semiware.pdf` | https://semiware.com/uploads/datasheet/SESMC24.pdf |
| `MF73T-1 5/7` | `MF73T-1_Cantherm.pdf` | https://www.cantherm.com/wp-content/uploads/2017/05/cantherm_mf73t1.pdf |

## Not Downloaded

These schematic labels are not unique enough to identify a reliable datasheet from the PDF alone:

- `X53F-8M`: crystal marking/family is not unique enough for a reliable manufacturer datasheet.
- `L1 485G`: common-mode choke marking is not unique enough for a reliable manufacturer datasheet.
- Generic passives and connector/header labels: values are captured in `../bom.csv`, but no specific manufacturer part numbers are present.
