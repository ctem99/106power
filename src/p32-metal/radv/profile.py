#!/usr/bin/env python3
"""profile.py <vulkaninfo's profile JSON> <metal2vulkan checkout> <name>: a device's profile put among metal2vulkan's, whose tools
take a device by the name of such a file."""
import hashlib, json, sys

raw = open(sys.argv[1], 'rb').read()
d = json.loads(raw)
(old, p), = d['profiles'].items()
prop = d['capabilities']['device']['properties'].get('VkPhysicalDeviceProperties', {})
p['capabilities'] = ['device']
out = {'$schema': d['$schema'],
       'provenance': {'source': 'vulkaninfo', 'command': 'vulkaninfo --json', 'sha256': hashlib.sha256(raw).hexdigest(),
                      'source_profile': old, 'device_name': prop.get('deviceName', old), 'host': "Mesa's amdgpu_noop_drm_shim, no card"},
       'capabilities': {'device': d['capabilities']['device']},
       'profiles': {'VP_M2V_' + sys.argv[3].replace('-', '_'): p}}
json.dump(out, open('%s/crates/metal2vulkan-validation/profiles/%s.json' % (sys.argv[2], sys.argv[3]), 'w'), indent=2)
