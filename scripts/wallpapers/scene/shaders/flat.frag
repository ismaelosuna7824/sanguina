uniform float g_Time;
void main() { gl_FragColor = vec4(mix(vec3(16.0, 208.0, 16.0), vec3(208.0, 16.0, 208.0), step(0.5, frac(g_Time / 2.0))) / 255.0, 1.0); }
