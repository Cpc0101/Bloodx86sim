// All artwork is drawn by the simulated app with CoreGraphics.
#import "Coast.h"

static void fill(CGContextRef c,unsigned rgb) {
    CGContextSetRGBFillColor(c,(rgb>>16)/255.0,((rgb>>8)&255)/255.0,(rgb&255)/255.0,1);
}
static void sky(CGContextRef c,int top,int end,unsigned a,unsigned b) {
    CGRect clip=CGContextGetClipBoundingBox(c);
    int start=CGRectGetMinY(clip)>top?(int)CGRectGetMinY(clip):top;
    int stop=CGRectGetMaxY(clip)<end?(int)CGRectGetMaxY(clip)+1:end;
    for (int i=start;i<stop;++i) {
        double t=(i-top)/(double)(end-top);
        double r=(a>>16)*(1-t)+(b>>16)*t;
        double g=((a>>8)&255)*(1-t)+((b>>8)&255)*t;
        double blue=(a&255)*(1-t)+(b&255)*t;
        CGContextSetRGBFillColor(c,r/255,g/255,blue/255,1);
        CGContextFillRect(c,CGRectMake(0,i,390,1.01));
    }
}
static void polygon(CGContextRef c,unsigned color,int n,const CGPoint *points) {
    fill(c,color);
    CGContextBeginPath(c);
    CGContextMoveToPoint(c,points[0].x,points[0].y);
    for (int i=1;i<n;i++) CGContextAddLineToPoint(c,points[i].x,points[i].y);
    CGContextClosePath(c);
    CGContextFillPath(c);
}
#define POLY(color, ...) polygon(c,color,sizeof((CGPoint[]){__VA_ARGS__})/sizeof(CGPoint),(CGPoint[]){__VA_ARGS__})
static void gull(CGContextRef c,int x,int y,double scale) {
    CGContextSaveGState(c);
    CGContextTranslateCTM(c,x,y);
    CGContextScaleCTM(c,scale,scale);
    CGContextSetRGBStrokeColor(c,0.08,0.22,0.25,0.84);
    CGContextSetLineWidth(c,1.8);
    CGContextBeginPath(c);
    CGContextMoveToPoint(c,-9,-4);
    CGContextAddCurveToPoint(c,-4,-4,-2,-2,0,1);
    CGContextAddCurveToPoint(c,2,-3,5,-5,10,-6);
    CGContextStrokePath(c);
    CGContextRestoreGState(c);
}
static void tower(CGContextRef c) {
    POLY(0xfff6df,{49,358},{56,309},{68,309},{74,358});
    POLY(0xe6b997,{65,309},{68,309},{74,358},{68,358});
    POLY(0xe76143,{53,330},{55,320},{69,320},{71,330});
    fill(c,0x173e46);
    CGContextFillRect(c,CGRectMake(52,308,20,3));
    CGContextFillRect(c,CGRectMake(55,297,14,12));
    CGContextFillRect(c,CGRectMake(61,285,2,12));
    CGContextFillRect(c,CGRectMake(59,339,4,7));
    POLY(0xeb6345,{52,298},{62,290},{72,298});
    fill(c,0xffd675);
    CGContextFillRect(c,CGRectMake(58,300,8,6));
    fill(c,0xfff6df);
    CGContextFillRect(c,CGRectMake(35,341,20,17));
    POLY(0xb84b35,{32,342},{39,334},{53,334},{54,342});
    fill(c,0x173e46);
    CGContextFillRect(c,CGRectMake(41,347,5,8));
}
static void boat(CGContextRef c) {
    POLY(0xfff8dc,{245,423},{265,391},{265,421});
    POLY(0xffaa72,{268,396},{281,422},{268,420});
    POLY(0x173c48,{243,425},{283,425},{276,431},{251,431});
    fill(c,0x31565c);
    CGContextFillRect(c,CGRectMake(266,389,1,37));
    fill(c,0x82cbc1);
    CGContextFillRect(c,CGRectMake(248,432,40,1));
    CGContextFillRect(c,CGRectMake(252,436,30,1));
}
@implementation Coast
- (void)setResting:(BOOL)b { _resting=b; [self setNeedsDisplay]; }
- (void)drawRect:(CGRect)rect {
    CGContextRef c=UIGraphicsGetCurrentContext();
    CGContextScaleCTM(c,self.bounds.size.width/390,self.bounds.size.height/560);
    sky(c,0,252,_resting?0xcecbe6:0x9edbdf,_resting?0xffddd3:0xf2f1d6);
    sky(c,252,365,_resting?0xffddd3:0xf2f1d6,_resting?0xffad91:0xffcb91);
    if (CGRectGetMaxY(rect)*560/self.bounds.size.height < 270) return;
    fill(c,_resting?0xfff9ce:0xff9461);
    CGContextFillEllipseInRect(c,CGRectMake(224,282,105,105));
    // Distant ridges on the far side of the bay.
    POLY(_resting?0xb89cae:0xbac2ad,{0,335},{54,339},{102,321},{131,329},{170,347},{205,343},
          {221,347},{263,329},{274,328},{291,337},{335,324},{390,327},{390,370},{0,370});
    POLY(_resting?0x9a8ca4:0x8eafa3,{0,356},{56,343},{92,344},{126,338},{161,349},{185,351},
          {214,359},{253,343},{282,349},{314,340},{351,301},{390,295},{390,371},{0,371});
    POLY(_resting?0x776f8f:0x5d9592,{185,369},{208,358},{232,357},{247,351},{295,353},
          {314,347},{330,330},{349,326},{366,312},{390,305},{390,371});
    sky(c,365,420,_resting?0xefaf9d:0xffd395,0x58b2b2);
    sky(c,420,560,0x58b2b2,0x0a3944);
    POLY(0x38757a,{264,375},{290,366},{302,360},{322,357},{342,341},{359,337},{390,317},{390,375});
    POLY(0x245766,{305,390},{319,382},{335,381},{341,369},{352,366},{366,350},{390,341},{390,390});
    POLY(0x397b7e,{0,357},{41,348},{62,351},{92,344},{101,352},{120,355},{131,364},{164,372},
          {180,378},{218,381},{0,382});
    tower(c);
    POLY(0x214e56,{0,336},{17,341},{30,349},{57,352},{84,350},{100,358},{110,377},{132,381},
          {140,392},{149,395},{177,399},{0,399});
    POLY(0x327172,{0,335},{18,340},{31,348},{57,350},{85,348},{101,358},{82,354},{48,357},{0,351});
    POLY(0x123f4b,{0,356},{23,353},{42,356},{48,378},{65,388},{72,384},{89,391},{94,404},
          {126,410},{0,411});
    // Reflections and wind streaks. Use a deterministic pattern across frames.
    uint32_t random=714;
    for (int i=0;i<96;++i) {
        random=random*1664525u+1013904223u;
        double y=368+(random%155);
        double x=(random>>8)%400;
        if (y<400 && (x<180 || x>300)) continue;
        CGContextSetRGBFillColor(c,0.91,0.98,0.9,0.19+(random%5)*0.05);
        CGContextFillRect(c,CGRectMake(x,y,3+((random>>20)%33),1));
    }
    for (int i=0;i<14;i++) {
        double width=36-(i%4)*6;
        CGContextSetRGBFillColor(c,1,0.92,0.74,0.88-i*0.05);
        CGContextFillRect(c,CGRectMake(271-width/2+(i*11%15),366+i*2.6,width,1.2));
    }
    boat(c);
    gull(c,123,288,0.9); gull(c,146,279,0.63); gull(c,151,299,0.5);
    POLY(0x0c3b46,{390,441},{372,452},{354,454},{337,468},{304,471},{292,483},{269,484},
          {247,505},{184,520},{390,560});
    POLY(0x0a303b,{0,441},{13,443},{31,453},{42,451},{74,470},{81,485},{109,489},{154,508},
          {204,511},{213,506},{241,504},{272,491},{304,495},{337,476},{360,478},{390,461},{390,560},{0,560});
}
@end
