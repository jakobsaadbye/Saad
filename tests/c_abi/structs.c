// The C functions of tests/c_abi/structs.sd, which eval calls: structs passed and returned by value, as System V does
// (compiled into libstructs.so by tools/linux/runtests.sh)
typedef struct { unsigned char r, g, b, a; } Color;
typedef struct { float x, y; } Vector2;
typedef struct { float x, y, width, height; } Rectangle;
typedef struct { unsigned int id; int width, height, mipmaps, format; } Texture;
typedef struct { long long id; double weight; } Mixed;
typedef struct { double weight; int id; } Mixed2;

int colorSum(Color c) { return c.r + c.g + c.b + c.a; }
float vecLength2(Vector2 v) { return v.x * v.x + v.y * v.y; }
Vector2 vecScale(Vector2 v, float s) { return (Vector2){ v.x * s, v.y * s }; }
float rectArea(Rectangle r) { return r.width * r.height; }
Rectangle rectGrow(Rectangle r, float by) { return (Rectangle){ r.x - by, r.y - by, r.width + 2 * by, r.height + 2 * by }; }
int textureArea(Texture t, int scale, Color tint) { return t.width * t.height * scale + tint.a; }
Texture makeTexture(int w, int h) { return (Texture){ 7, w, h, 1, 4 }; }
Mixed makeMixed(long long id, double w) { return (Mixed){ id, w }; }
double mixedSum(Mixed m, Mixed2 m2) { return m.id + m.weight + m2.weight + m2.id; }
Mixed2 makeMixed2(double w, int id) { return (Mixed2){ w, id }; }
// More than 6 integers and 8 floats: the rest go on the stack, in order
long long many(long long a, long long b, long long c, long long d, long long e, long long f, long long g, Texture t, long long h) {
    return a + 2*b + 3*c + 4*d + 5*e + 6*f + 7*g + 8*t.width + 9*h;
}
double manyFloats(double a, double b, double c, double d, double e, double f, double g, double h, double i, Vector2 v, double j) {
    return a + b + c + d + e + f + g + h + 10*i + 100*v.x + 1000*v.y + 10000*j;
}
