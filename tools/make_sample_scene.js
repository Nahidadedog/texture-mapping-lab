// 生成 data/gltf/pbr_showcase.gltf：
// 多节点场景 + PBR 材质（外部贴图 / 纯色金属 / 塑料 / 陶瓷）+ KHR_lights_punctual 点光。
// 用法：node tools/make_sample_scene.js
const fs = require('fs');
const path = require('path');

const parts = [];
const bufferViews = [];
const accessors = [];
const meshes = [];
let offset = 0;

function addView(buffer, target) {
    const pad = (4 - (offset % 4)) % 4;
    if (pad) {
        parts.push(Buffer.alloc(pad));
        offset += pad;
    }
    const view = { buffer: 0, byteOffset: offset, byteLength: buffer.length };
    if (target) view.target = target;
    bufferViews.push(view);
    parts.push(buffer);
    offset += buffer.length;
    return bufferViews.length - 1;
}

function addAccessor(view, componentType, count, type, min, max) {
    const acc = { bufferView: view, componentType, count, type };
    if (min) {
        acc.min = min;
        acc.max = max;
    }
    accessors.push(acc);
    return accessors.length - 1;
}

function makeMesh(name, positions, normals, uvs, indices, material) {
    const posView = addView(Buffer.from(new Float32Array(positions).buffer), 34962);
    const nrmView = addView(Buffer.from(new Float32Array(normals).buffer), 34962);
    const uvView = addView(Buffer.from(new Float32Array(uvs).buffer), 34962);
    const idxView = addView(Buffer.from(new Uint32Array(indices).buffer), 34963);

    const min = [Infinity, Infinity, Infinity];
    const max = [-Infinity, -Infinity, -Infinity];
    for (let i = 0; i < positions.length; i += 3) {
        for (let k = 0; k < 3; ++k) {
            min[k] = Math.min(min[k], positions[i + k]);
            max[k] = Math.max(max[k], positions[i + k]);
        }
    }
    const posAcc = addAccessor(posView, 5126, positions.length / 3, 'VEC3', min, max);
    const nrmAcc = addAccessor(nrmView, 5126, normals.length / 3, 'VEC3');
    const uvAcc = addAccessor(uvView, 5126, uvs.length / 2, 'VEC2');
    const idxAcc = addAccessor(idxView, 5125, indices.length, 'SCALAR');
    meshes.push({
        name,
        primitives: [{
            attributes: { POSITION: posAcc, NORMAL: nrmAcc, TEXCOORD_0: uvAcc },
            indices: idxAcc,
            material,
        }],
    });
    return meshes.length - 1;
}

function sphereGeometry(radius, segments, rings) {
    const positions = [], normals = [], uvs = [], indices = [];
    for (let ring = 0; ring <= rings; ++ring) {
        const theta = (ring / rings) * Math.PI;
        const sinTheta = Math.sin(theta);
        const cosTheta = Math.cos(theta);
        for (let seg = 0; seg <= segments; ++seg) {
            const phi = (seg / segments) * Math.PI * 2;
            const x = sinTheta * Math.cos(phi);
            const y = cosTheta;
            const z = sinTheta * Math.sin(phi);
            positions.push(x * radius, y * radius, z * radius);
            normals.push(x, y, z);
            uvs.push(seg / segments, ring / rings);
        }
    }
    const stride = segments + 1;
    for (let ring = 0; ring < rings; ++ring) {
        for (let seg = 0; seg < segments; ++seg) {
            const a = ring * stride + seg;
            const b = a + stride;
            const c = b + 1;
            const d = a + 1;
            indices.push(a, c, b, a, d, c);
        }
    }
    return { positions, normals, uvs, indices };
}

function cubeGeometry(half) {
    const positions = [], normals = [], uvs = [], indices = [];
    const faces = [
        { n: [1, 0, 0], v: [[1, -1, -1], [1, 1, -1], [1, 1, 1], [1, -1, 1]] },
        { n: [-1, 0, 0], v: [[-1, -1, 1], [-1, 1, 1], [-1, 1, -1], [-1, -1, -1]] },
        { n: [0, 1, 0], v: [[-1, 1, 1], [1, 1, 1], [1, 1, -1], [-1, 1, -1]] },
        { n: [0, -1, 0], v: [[-1, -1, -1], [1, -1, -1], [1, -1, 1], [-1, -1, 1]] },
        { n: [0, 0, 1], v: [[-1, -1, 1], [1, -1, 1], [1, 1, 1], [-1, 1, 1]] },
        { n: [0, 0, -1], v: [[1, -1, -1], [-1, -1, -1], [-1, 1, -1], [1, 1, -1]] },
    ];
    const faceUv = [[0, 1], [1, 1], [1, 0], [0, 0]];
    faces.forEach((face, index) => {
        const base = index * 4;
        face.v.forEach((vertex, vi) => {
            positions.push(vertex[0] * half, vertex[1] * half, vertex[2] * half);
            normals.push(face.n[0], face.n[1], face.n[2]);
            uvs.push(faceUv[vi][0], faceUv[vi][1]);
        });
        indices.push(base, base + 1, base + 2, base, base + 2, base + 3);
    });
    return { positions, normals, uvs, indices };
}

function planeGeometry(half, uvScale) {
    const positions = [-half, 0, -half, half, 0, -half, half, 0, half, -half, 0, half];
    const normals = [0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1, 0];
    const uvs = [0, 0, uvScale, 0, uvScale, uvScale, 0, uvScale];
    const indices = [0, 2, 1, 0, 3, 2];
    return { positions, normals, uvs, indices };
}

const plane = planeGeometry(10, 6);
const sphere = sphereGeometry(1, 48, 32);
const cube = cubeGeometry(0.7);

const planeMesh = makeMesh('地面', plane.positions, plane.normals, plane.uvs, plane.indices, 0);
const goldMesh = makeMesh('金属球', sphere.positions, sphere.normals, sphere.uvs, sphere.indices, 1);
const cubeMesh = makeMesh('塑料方块', cube.positions, cube.normals, cube.uvs, cube.indices, 2);
const ceramicMesh = makeMesh('陶瓷球', sphere.positions, sphere.normals, sphere.uvs, sphere.indices, 3);

const buffer = Buffer.concat(parts);
const gltf = {
    asset: { version: '2.0', generator: 'tools/make_sample_scene.js' },
    scene: 0,
    scenes: [{ name: 'PBR 展示场景', nodes: [0] }],
    nodes: [
        { name: 'PBR 展示台', children: [1, 2, 3, 4, 5] },
        { name: '石板地面', mesh: planeMesh },
        { name: '金色金属球', mesh: goldMesh, translation: [-2.3, 1.05, 0] },
        {
            name: '红色塑料方块', mesh: cubeMesh, translation: [2.3, 0.7, 0],
            rotation: [0, Math.sin((10 * Math.PI) / 180), 0, Math.cos((10 * Math.PI) / 180)],
        },
        { name: '陶瓷球', mesh: ceramicMesh, translation: [0, 1.0, -2.8] },
        {
            name: '暖色补光', translation: [4, 4.5, 3],
            extensions: { KHR_lights_punctual: { light: 0 } },
        },
    ],
    meshes,
    materials: [
        {
            name: '石板地面',
            pbrMetallicRoughness: {
                baseColorTexture: { index: 0 },
                metallicFactor: 0.0,
                roughnessFactor: 0.9,
            },
        },
        {
            name: '金色金属',
            pbrMetallicRoughness: {
                baseColorFactor: [1.0, 0.766, 0.336, 1.0],
                metallicFactor: 1.0,
                roughnessFactor: 0.22,
            },
        },
        {
            name: '红色塑料',
            pbrMetallicRoughness: {
                baseColorFactor: [0.72, 0.08, 0.06, 1.0],
                metallicFactor: 0.0,
                roughnessFactor: 0.35,
            },
        },
        {
            name: '白色陶瓷',
            pbrMetallicRoughness: {
                baseColorFactor: [0.92, 0.93, 0.95, 1.0],
                metallicFactor: 0.0,
                roughnessFactor: 0.08,
            },
        },
    ],
    textures: [{ sampler: 0, source: 0 }],
    samplers: [{ magFilter: 9729, minFilter: 9987, wrapS: 10497, wrapT: 10497 }],
    images: [{ uri: '../texture/cobblestone_floor_001.jpg', mimeType: 'image/jpeg' }],
    accessors,
    bufferViews,
    buffers: [{ byteLength: buffer.length, uri: 'data:application/octet-stream;base64,' + buffer.toString('base64') }],
    extensionsUsed: ['KHR_lights_punctual'],
    extensions: {
        KHR_lights_punctual: {
            lights: [{ type: 'point', name: '暖色补光', color: [1.0, 0.75, 0.5], intensity: 60.0, range: 15.0 }],
        },
    },
};

const output = path.join(__dirname, '..', 'data', 'gltf', 'pbr_showcase.gltf');
fs.mkdirSync(path.dirname(output), { recursive: true });
fs.writeFileSync(output, JSON.stringify(gltf, null, 1));
console.log('written', output, (fs.statSync(output).size / 1024).toFixed(1) + ' KB');
