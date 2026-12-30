// Single-line editing at the insertion point after the last character.
// Changes requested by the user go through the delegate before notification.
#include "ui_internal.h"

@implementation UITextField {
    BOOL _transition;
}
- (instancetype)initWithFrame:(CGRect)frame {
    if ((self=[super initWithFrame:frame])) {
        _text=@"";
        _font=[UIFont systemFontOfSize:17];
        _textColor=UIColor.labelColor;
    }
    return self;
}
- (void)setText:(NSString *)text { _text=[text copy] ?: @""; [self setNeedsDisplay]; }
- (void)setPlaceholder:(NSString *)text { _placeholder=[text copy]; [self setNeedsDisplay]; }
- (void)setFont:(UIFont *)font { _font=font ?: [UIFont systemFontOfSize:17]; [self setNeedsDisplay]; }
- (void)setTextColor:(UIColor *)color { _textColor=color ?: UIColor.labelColor; [self setNeedsDisplay]; }
- (void)setTextAlignment:(NSTextAlignment)a { _textAlignment=a; [self setNeedsDisplay]; }
- (void)setBorderStyle:(UITextBorderStyle)s { _borderStyle=s; [self setNeedsDisplay]; }
- (void)setSecureTextEntry:(BOOL)s { _secureTextEntry=s; [self setNeedsDisplay]; }
- (void)setEnabled:(BOOL)enabled {
    [super setEnabled:enabled];
    if (!enabled) [self bx_resign:YES];
}
- (BOOL)isEditing { return self.isFirstResponder; }
- (BOOL)hasText { return self.text.length!=0; }
- (BOOL)canBecomeFirstResponder {
    if (!self.enabled || !self.window || _transition) return NO;
    for (UIView *v=self;v;v=v.superview)
        if (v.hidden || v.alpha<=0.01 || !v.userInteractionEnabled) return NO;
    return YES;
}
- (BOOL)becomeFirstResponder {
    if (self.editing) return YES;
    if (!self.canBecomeFirstResponder) return NO;
    _transition=YES;
    id<UITextFieldDelegate> d=_delegate;
    BOOL allowed=![d respondsToSelector:@selector(textFieldShouldBeginEditing:)] ||
                 [d textFieldShouldBeginEditing:self];
    _transition=NO;
    if (!allowed || ![super becomeFirstResponder]) return NO;
    if (_clearsOnBeginEditing) self.text=@"";
    [self setNeedsDisplay];
    if ([d respondsToSelector:@selector(textFieldDidBeginEditing:)]) [d textFieldDidBeginEditing:self];
    if (self.editing) [self sendActionsForControlEvents:UIControlEventEditingDidBegin];
    return self.editing;
}
- (BOOL)canResignFirstResponder {
    if (_transition) return NO;
    _transition=YES;
    id<UITextFieldDelegate> d=_delegate;
    BOOL allowed=![d respondsToSelector:@selector(textFieldShouldEndEditing:)] ||
                 [d textFieldShouldEndEditing:self];
    _transition=NO;
    return allowed;
}
- (void)bx_didResign {
    [self setNeedsDisplay];
    id<UITextFieldDelegate> d=_delegate;
    if ([d respondsToSelector:@selector(textFieldDidEndEditing:)]) [d textFieldDidEndEditing:self];
    [self sendActionsForControlEvents:UIControlEventEditingDidEnd];
}
- (void)bx_edit:(NSRange)range replacement:(NSString *)value {
    NSString *old=self.text;
    id<UITextFieldDelegate> d=_delegate;
    if ([d respondsToSelector:@selector(textField:shouldChangeCharactersInRange:replacementString:)] &&
        ![d textField:self shouldChangeCharactersInRange:range replacementString:value]) return;
    if (old!=self.text || !self.editing) return;
    NSString *updated=[old stringByReplacingCharactersInRange:range withString:value];
    if (!updated || [updated isEqualToString:old]) return;
    self.text=updated;
    [self sendActionsForControlEvents:UIControlEventEditingChanged];
}
- (void)deleteBackward {
    if (!self.editing || !self.hasText) return;
    NSRange cluster=[_text rangeOfComposedCharacterSequenceAtIndex:_text.length-1];
    [self bx_edit:cluster replacement:@""];
}
- (BOOL)bx_type:(NSString *)value {
    if (!self.editing || !self.enabled || !value.length) return NO;
    if ([value isEqualToString:@"\b"] || [value isEqualToString:@"\x7f"]) {
        [self deleteBackward];
        return YES;
    }
    if ([value isEqualToString:@"\n"] || [value isEqualToString:@"\r"]) {
        id<UITextFieldDelegate> d=_delegate;
        if ([d respondsToSelector:@selector(textFieldShouldReturn:)] && ![d textFieldShouldReturn:self])
            return YES;
        [self sendActionsForControlEvents:UIControlEventEditingDidEndOnExit|UIControlEventPrimaryActionTriggered];
        [self resignFirstResponder];
        return YES;
    }
    const unsigned char *s=(const unsigned char *)value.fileSystemRepresentation;
    if (!s || strlen((const char *)s)+strlen(self.text.UTF8String)>4096) return NO;
    for (;*s;++s) if (*s<32 || *s==127) return NO;
    [self bx_edit:NSMakeRange(self.text.length,0) replacement:value];
    return YES;
}
- (void)insertText:(NSString *)text { [self bx_type:text]; }

// A secure field exposes only masks to drawing and the accessibility tree.
- (NSString *)bx_value {
    if (!_secureTextEntry || !_text.length) return _text;
    NSUInteger n=_text.length;
    if (n>4096) n=4096;
    char *buf=malloc(n+1);
    if (!buf) return @"";
    memset(buf,'*',n);
    buf[n]=0;
    NSString *value=[NSString stringWithUTF8String:buf];
    free(buf);
    return value;
}
- (CGRect)textRectForBounds:(CGRect)b { return CGRectInset(b,_borderStyle?9:2,1); }
- (CGRect)editingRectForBounds:(CGRect)b { return [self textRectForBounds:b]; }
- (CGRect)placeholderRectForBounds:(CGRect)b { return [self textRectForBounds:b]; }
- (CGSize)sizeThatFits:(CGSize)size {
    (void)size;
    NSString *value=self.hasText ? self.bx_value : _placeholder;
    return CGSizeMake([_font bx_width:value draw:NULL x:0 center:0]+20,_font.lineHeight+16);
}
- (void)drawRect:(CGRect)rect {
    (void)rect;
    CGContextRef c=UIGraphicsGetCurrentContext();
    if (!c) return;
    if (_borderStyle) {
        CGRect outline=CGRectInset(self.bounds,1,1);
        UIBezierPath *shape=_borderStyle==UITextBorderStyleRoundedRect ?
            [UIBezierPath bezierPathWithRoundedRect:outline cornerRadius:8] :
            [UIBezierPath bezierPathWithRect:outline];
        shape.lineWidth=self.editing ? 2 : 1;
        [(self.editing ? self.tintColor : [UIColor colorWithWhite:0.76 alpha:1]) setStroke];
        [shape stroke];
    }
    BOOL hint=!self.hasText;
    CGRect b=hint ? [self placeholderRectForBounds:self.bounds] :
        self.editing ? [self editingRectForBounds:self.bounds] : [self textRectForBounds:self.bounds];
    if (CGRectIsEmpty(b)) return;
    NSString *value=hint ? _placeholder : self.bx_value;
    double w=[_font bx_width:value draw:NULL x:0 center:0], x=b.origin.x;
    double remaining=b.size.width-w-2;
    if (self.editing && !hint && remaining<0) x+=remaining;
    else if (_textAlignment==NSTextAlignmentCenter) x+=remaining/2;
    else if (_textAlignment==NSTextAlignmentRight) x+=remaining;
    CGContextSaveGState(c);
    CGContextClipToRect(c,b);
    [(hint || !self.enabled ? [UIColor colorWithWhite:0.5 alpha:1] : _textColor) setFill];
    [_font bx_width:value draw:c x:x center:CGRectGetMidY(b)];
    if (self.editing) {
        [self.tintColor setFill];
        double caret=hint ? b.origin.x : x+w;
        UIRectFill(CGRectMake(__builtin_round(caret),CGRectGetMidY(b)-_font.lineHeight/2,2,_font.lineHeight));
    }
    CGContextRestoreGState(c);
}
@end
