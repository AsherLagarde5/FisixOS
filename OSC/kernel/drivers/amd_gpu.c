#include "amd_gpu.h"
#include "pci.h"

int amd_gpu_classify_id(uint16_t device_id, const char **name_out,
                        const char **rdna_out)
{
    const char *name = "AMD display";
    const char *rdna = "";
    int zclass = 0;
    if (device_id == 0x15BFu) {
        /* Phoenix1 / Hawk Point iGPU, RDNA 3. Verified from
           public PCI listings (1002:15bf Phoenix1) and Z1
           Extreme system reports (deviceId 0x15bf). */
        name = "Phoenix/Hawk Point iGPU";
        rdna = "RDNA 3";
        zclass = 1;
    } else if (device_id == 0x150Eu) {
        /* Strix Point iGPU, RDNA 3.5 (Radeon 890M class in
           Z2 Extreme systems). */
        name = "Strix Point iGPU";
        rdna = "RDNA 3.5";
        zclass = 1;
    }
    if (name_out) *name_out = name;
    if (rdna_out) *rdna_out = rdna;
    return zclass;
}

int amd_gpu_detect(amd_gpu_info_t *out)
{
    pci_device_t list[256];
    int count = 0, i;
    if (!out) return 0;
    out->present = 0; out->device_id = 0; out->bar0 = 0;
    out->gop_fallback = 1; out->accelerated = 0;
    out->igpu_name = "AMD display"; out->rdna = "";
    out->zseries_class = 0;
    if (!pci_scan_all(list, 256, &count)) return 0;
    if (count > 256) count = 256; /* pci_scan_all reports total, list holds 256 */
    for (i = 0; i < count; i++) {
        if (list[i].vendor_id == 0x1002u && list[i].class_code == 0x03u) {
            out->present = 1;
            out->device_id = list[i].device_id;
            out->bar0 = pci_read_bar64(&list[i], 0);
            out->gop_fallback = 1;
            out->accelerated = 0;
            out->zseries_class = amd_gpu_classify_id(
                out->device_id, &out->igpu_name, &out->rdna);
            return 1;
        }
    }
    return 0;
}

int amd_gpu_is_present(void)
{
    amd_gpu_info_t info;
    return amd_gpu_detect(&info);
}
