package com.rubyfpv.android;

import android.hardware.usb.UsbConstants;
import android.hardware.usb.UsbDevice;
import android.hardware.usb.UsbEndpoint;
import android.hardware.usb.UsbInterface;
import android.hardware.usb.UsbManager;

import java.util.ArrayList;
import java.util.List;

/** USB devices that may be Wi-Fi adapters devourer can drive (see res/xml/usb_device_filter.xml). */
final class UsbRadios {
    private static final int[] VENDORS = {
        0x0bda, // Realtek
        0x2357, // TP-Link
        0x7392, // Edimax
        0x0b05, // ASUS
        0x0846, // Netgear
        0x2001, // D-Link
        0x13b1, // Linksys
    };

    private UsbRadios() {}

    static boolean isCandidate(UsbDevice device) {
        if (device == null) {
            return false;
        }
        boolean knownVendor = false;
        for (int vendor : VENDORS) {
            if (device.getVendorId() == vendor) {
                knownVendor = true;
                break;
            }
        }
        return knownVendor && hasWifiInterface(device);
    }

    /**
     * Wi-Fi adapters have a vendor-specific interface with one bulk-IN and
     * several bulk-OUT endpoints; USB ethernet and card readers from the same
     * vendors do not. Same rule as looks_like_wifi_interface() in native code.
     */
    static boolean hasWifiInterface(UsbDevice device) {
        if (device.getInterfaceCount() == 0) {
            return true; // not configured yet: let the driver decide
        }
        for (int i = 0; i < device.getInterfaceCount(); i++) {
            UsbInterface intf = device.getInterface(i);
            if (intf.getInterfaceClass() != UsbConstants.USB_CLASS_VENDOR_SPEC) {
                continue;
            }
            int bulkIn = 0;
            int bulkOut = 0;
            for (int e = 0; e < intf.getEndpointCount(); e++) {
                UsbEndpoint ep = intf.getEndpoint(e);
                if (ep.getType() != UsbConstants.USB_ENDPOINT_XFER_BULK) {
                    continue;
                }
                if (ep.getDirection() == UsbConstants.USB_DIR_IN) {
                    bulkIn++;
                } else {
                    bulkOut++;
                }
            }
            if (bulkIn >= 1 && bulkOut >= 2) {
                return true;
            }
        }
        return false;
    }

    static List<UsbDevice> findCandidates(UsbManager usb) {
        List<UsbDevice> result = new ArrayList<>();
        for (UsbDevice device : usb.getDeviceList().values()) {
            if (isCandidate(device)) {
                result.add(device);
            }
        }
        return result;
    }
}
