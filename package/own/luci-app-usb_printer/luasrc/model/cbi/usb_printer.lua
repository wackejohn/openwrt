--[[
LuCI - Lua Configuration Interface

Copyright 2008 Steven Barth <steven@midlink.org>
Copyright 2005-2013 hackpascal <hackpascal@gmail.com>

Licensed under the Apache License, Version 2.0 (the "License");
you may not use this file except in compliance with the License.
You may obtain a copy of the License at

	http://www.apache.org/licenses/LICENSE-2.0

$Id$
]]--

require "luci.util"
local uci = luci.model.uci.cursor_state()

m = Map("usb_printer", translate("USB Printer Server"),
	translate("Shares multiple USB printers via TCP/IP.<br />When modified bingings, re-plug usb connectors to take effect."))

function hex_align(hex, num)
	local len = num - string.len(hex)

	return string.rep("0", len) .. hex
end

function detect_usb_printers()
	local data = {}

	local lps = luci.util.execi("/usr/bin/detectlp")

	for value in lps do
		local row = {}

		--[[
			detectlp 的输出格式：
			设备名，VID/PID/?,描述，型号
		]]--

		local pos = string.find(value, ",")
		local devname = string.sub(value, 1, pos - 1)
		local value = string.sub(value, pos + 1, string.len(value))

		local pos = string.find(value, ",")
		local product = string.sub(value, 1, pos - 1)
		local value = string.sub(value, pos + 1, string.len(value))

		local pos = string.find(value, ",")
		local model = string.sub(value, 1, pos - 1)
		local value = string.sub(value, pos + 1, string.len(value))

		local pos = string.find(value, ",")
		local name = string.sub(value, 1, pos - 1)
		local value = string.sub(value, pos + 1, string.len(value))

		local pos = string.find(value, ",")
		local status = string.sub(value, 1, pos - 1)
		local value = string.sub(value, pos + 1, string.len(value))

		local pos = string.find(value, ",")
		local process = string.sub(value, 1, pos - 1)
		local value = string.sub(value, pos + 1, string.len(value))

		local pos = string.find(value, ",")
		local port = string.sub(value, 1, pos - 1)
		local value = string.sub(value, pos + 1, string.len(value))

		local pos = string.find(product, "/");
		local vid = string.sub(product, 1, pos - 1)
		local pid = string.sub(product, pos + 1, string.len(product))

		local pos = string.find(pid, "/")
		local pid = string.sub(pid, 1, pos - 1)

		row["description"] = name
		row["model"] = model
		row["id"] = hex_align(vid, 4) .. ":" .. hex_align(pid, 4)
		row["name"] = devname
		row["product"] = product
		row["status"] = status
		row["process"] = process
		row["port"] = "USB" .. port + 1 .. "/" .. 910 .. port

		table.insert(data, row)
	end

	return data
end

local printers = detect_usb_printers()

v = m:section(Table, printers, translate("Detected printers"))

v:option(DummyValue, "description", translate("Description"))
v:option(DummyValue, "model", translate("Printer Model"))
v:option(DummyValue, "id", translate("VID/PID"))
v:option(DummyValue, "name", translate("Device Name"))
v:option(DummyValue, "status", translate("Status"))
v:option(DummyValue, "process", translate("Process"))
v:option(DummyValue, "port", translate("USB Port/IP Port"))


s = m:section(TypedSection, "printer", translate("Printing/Scan Mode Setting"))
s.addremove = true
s.anonymous = true

d = s:option(Value, "device", translate("Device"))
d.rmempty = true

s:option(Flag, "bidirectional", translate("Bidirectional mode"))

s:option(Flag, "scanmode", translate("Scan mode"), translate("Note: Enable scanmode will disable printing."))

return m
