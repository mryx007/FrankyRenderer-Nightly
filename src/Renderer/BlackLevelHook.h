#pragma once
#include <libplacebo/colorspace.h>
#include <libplacebo/shaders/custom.h>
#include <libplacebo/shaders/sampling.h>
#include <cstdio>

// Black Level (issue #133): a film's raised black becomes real black. The
// chosen signal level goes to 0, the shadows above follow smoothly and
// everything from the knee up stays as it is. The brightest channel decides
// and all three are scaled alike in light, so the colours keep their hue.
struct BlackLevelHook
{
    static constexpr uint64_t Signature = 0x424c41434b4c5645ULL;
    float level = 0; // share of the signal range, 0=off
    pl_hook hook = {};

    BlackLevelHook()
    {
        hook.stages = PL_HOOK_RGB;
        hook.input = PL_HOOK_SIG_TEX;
        hook.priv = this;
        hook.signature = Signature;
        hook.hook = Run;
    }

    static pl_hook_res Run(void* priv, const pl_hook_params* p)
    {
        pl_hook_res r = {};
        r.output = PL_HOOK_SIG_NONE;
        r.repr = p->repr;
        r.color = p->color;
        r.components = p->components;
        r.rect = p->rect;
        const float level = static_cast<BlackLevelHook*>(priv)->level;
        if (!(level > 0) || p->color.transfer == PL_COLOR_TRC_LINEAR)
            return r;
        // Fixed geometry, for the same reason as in TonalHook.
        r.output = PL_HOOK_SIG_COLOR;
        r.sh = pl_dispatch_begin(p->dispatch);
        pl_sample_src source = {};
        source.tex = p->tex;
        source.components = p->components;
        source.new_w = p->tex->params.w;
        source.new_h = p->tex->params.h;
        if (!pl_shader_sample_direct(r.sh, &source))
        {
            r.failed = true;
            return r;
        }
        // Gamma and dark HLG signals are powers of light: one factor on the
        // signal keeps the ratios. PQ needs the way through light.
        static constexpr char Scale[] = "color.rgb=max(color.rgb,vec3(0.0))*(to/max(m,1e-6));";
        static constexpr char ScalePq[] = R"GLSL(
            const float m1=0.1593017578125,m2=78.84375,c1=0.8359375,c2=18.8515625,c3=18.6875;
            vec4 e=pow(clamp(vec4(color.rgb,m),0.0,1.0),vec4(1.0/m2));
            vec4 light=pow(max(e-c1,0.0)/(c2-c3*e),vec4(1.0/m1));
            float t=pow(to,1.0/m2);
            float wanted=pow(max(t-c1,0.0)/(c2-c3*t),1.0/m1);
            vec3 q=pow(light.rgb*(wanted/max(light.a,1e-12)),vec3(m1));
            color.rgb=to>0.0?pow((c1+c2*q)/(1.0+c3*q),vec3(m2)):vec3(0.0);)GLSL";
        char body[2048];
        sprintf_s(body,
                  R"GLSL({
            float black=franky_black_level;
            float knee=max(0.15,4.0*black);
            float m=max(color.r,max(color.g,color.b));
            if(m<knee){
            float d=(knee-m)/(knee-black);
            float to=m>black?max(m-black*d*d,0.0):0.0;
            %s
            }
        })GLSL",
                  p->color.transfer == PL_COLOR_TRC_PQ ? ScalePq : Scale);
        // A uniform: changing the level compiles nothing.
        pl_shader_var variable = {};
        variable.var = pl_var_float("franky_black_level");
        variable.data = &static_cast<BlackLevelHook*>(priv)->level;
        variable.dynamic = true;
        pl_custom_shader custom = {};
        custom.description = "Black Level";
        custom.input = custom.output = PL_SHADER_SIG_COLOR;
        custom.body = body;
        custom.variables = &variable;
        custom.num_variables = 1;
        custom.output_w = p->tex->params.w;
        custom.output_h = p->tex->params.h;
        r.failed = !pl_shader_custom(r.sh, &custom);
        return r;
    }
};
