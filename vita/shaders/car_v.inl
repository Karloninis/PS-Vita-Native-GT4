float4 p = c[0] * position.x + c[1] * position.y + c[2] * position.z + c[3];
float3 light = max(c[6].xyz * normal.x + c[7].xyz * normal.y + c[8].xyz * normal.z, FLOAT3(0.0f, 0.0f, 0.0f));
float3 shade = c[9].xyz * light.x + c[10].xyz * light.y + c[11].xyz * light.z + c[12].xyz;
shade = min(shade * paint.xyz, c[14].xxx);
o_position.xyz = (p.xyz * c[4].xyz + p.www * c[5].xyz) * window_scale.xyz + p.www * window_offset.xyz;
o_position.w = p.w;
o_color.xyz = shade * (1.0f / 255.0f);
o_color.w = 1.0f;
