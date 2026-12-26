from PIL import Image, ImageDraw
import os

def make(size):
    S = size * 4
    im = Image.new('RGBA', (S, S), (0, 0, 0, 0))
    grad = Image.new('RGBA', (S, S), (0, 0, 0, 0))
    px = grad.load()
    c1 = (47, 123, 246); c2 = (57, 186, 255)
    for y in range(S):
        t = y / (S - 1)
        r = int(c1[0] + (c2[0] - c1[0]) * t)
        g = int(c1[1] + (c2[1] - c1[1]) * t)
        b = int(c1[2] + (c2[2] - c1[2]) * t)
        for x in range(S):
            px[x, y] = (r, g, b, 255)
    mask = Image.new('L', (S, S), 0)
    d = ImageDraw.Draw(mask)
    d.rounded_rectangle([int(S * .04), int(S * .04), int(S * .96), int(S * .96)], radius=int(S * .24), fill=255)
    im.paste(grad, (0, 0), mask)
    dr = ImageDraw.Draw(im)
    w = (255, 255, 255, 245)
    x0, y0, x1, y1 = int(S * .20), int(S * .25), int(S * .72), int(S * .60)
    dr.rounded_rectangle([x0, y0, x1, y1], radius=int(S * .055), outline=w, width=int(S * .055))
    dr.rounded_rectangle([int(S * .40), int(S * .60), int(S * .54), int(S * .67)], radius=int(S * .02), fill=w)
    dr.rounded_rectangle([int(S * .34), int(S * .67), int(S * .60), int(S * .72)], radius=int(S * .025), fill=w)
    x0, y0, x1, y1 = int(S * .53), int(S * .43), int(S * .82), int(S * .78)
    dr.rounded_rectangle([x0, y0, x1, y1], radius=int(S * .075), fill=(47, 123, 246, 255), outline=w, width=int(S * .05))
    dr.rounded_rectangle([int(S * .63), int(S * .71), int(S * .72), int(S * .725)], radius=int(S * .01), fill=w)
    dr.line([(int(S * .33), int(S * .42)), (int(S * .46), int(S * .42))], fill=w, width=int(S * .045))
    dr.polygon([(int(S * .47), int(S * .36)), (int(S * .55), int(S * .42)), (int(S * .47), int(S * .48))], fill=w)
    return im.resize((size, size), Image.LANCZOS)

if __name__ == '__main__':
    out = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'app.ico')
    imgs = [make(s) for s in (16, 24, 32, 48, 64, 128, 256)]
    imgs[-1].save(out, format='ICO', sizes=[(s, s) for s in (16, 24, 32, 48, 64, 128, 256)])
    print('saved', out, os.path.getsize(out))