"""Markup in the manner of the common template makers: the tables, wrappers, conditional comments and
style sheets they put around whatever the sender wrote."""

# ── MJML ────────────────────────────────────────────────────────
MJ_FONT = "Ubuntu, Helvetica, Arial, sans-serif"


def mjml(sections, bg="#F4F4F4", title="", preview="", extra="", cols=(100, 50, 33.333333333333336, 25, 66.66666666666667), dark=""):
    def cls(c): return f"mj-column-per-{str(c).replace('.', '-')}"
    media = "\n".join(f"        .{cls(c)} {{ width:{c}% !important; max-width: {c}%; }}" for c in cols)
    pre = f'<div style="display:none;font-size:1px;color:#ffffff;line-height:1px;max-height:0px;max-width:0px;opacity:0;overflow:hidden;">{preview}</div>' if preview else ""
    return f"""<!doctype html>
<html xmlns="http://www.w3.org/1999/xhtml" xmlns:v="urn:schemas-microsoft-com:vml" xmlns:o="urn:schemas-microsoft-com:office:office">
  <head>
    <title>{title}</title>
    <!--[if !mso]><!-->
    <meta http-equiv="X-UA-Compatible" content="IE=edge">
    <!--<![endif]-->
    <meta http-equiv="Content-Type" content="text/html; charset=UTF-8">
    <meta name="viewport" content="width=device-width, initial-scale=1">
    <style type="text/css">
      #outlook a {{ padding:0; }}
      body {{ margin:0;padding:0;-webkit-text-size-adjust:100%;-ms-text-size-adjust:100%; }}
      table, td {{ border-collapse:collapse;mso-table-lspace:0pt;mso-table-rspace:0pt; }}
      img {{ border:0;height:auto;line-height:100%; outline:none;text-decoration:none;-ms-interpolation-mode:bicubic; }}
      p {{ display:block;margin:13px 0; }}
    </style>
    <!--[if mso]>
    <noscript><xml><o:OfficeDocumentSettings><o:AllowPNG/><o:PixelsPerInch>96</o:PixelsPerInch></o:OfficeDocumentSettings></xml></noscript>
    <![endif]-->
    <!--[if lte mso 11]><style type="text/css">.mj-outlook-group-fix {{ width:100% !important; }}</style><![endif]-->
    <!--[if !mso]><!-->
    <link href="https://fonts.googleapis.com/css?family=Ubuntu:300,400,500,700" rel="stylesheet" type="text/css">
    <style type="text/css">@import url(https://fonts.googleapis.com/css?family=Ubuntu:300,400,500,700);</style>
    <!--<![endif]-->
    <style type="text/css">
      @media only screen and (min-width:480px) {{
{media}
      }}
    </style>
    <style media="screen and (min-width:480px)">.moz-text-html .mj-column-per-100 {{ width:100% !important; max-width: 100%; }}</style>
    <style type="text/css">
    @media only screen and (max-width:480px) {{ table.mj-full-width-mobile {{ width: 100% !important; }} td.mj-full-width-mobile {{ width: auto !important; }} }}
    {extra}</style>{dark}
  </head>
  <body style="word-spacing:normal;background-color:{bg};">
    {pre}
    <div style="background-color:{bg};">
{"".join(sections)}
    </div>
  </body>
</html>"""


def mj_section(columns, bg="#ffffff", pad="20px 0", width=600, direction="ltr", full=None, url=None, radius="", border=""):
    """columns: [(percent, [content…])]"""
    ground = f"background:{bg};background-color:{bg};" if not url else f"background:{bg} url('{url}') center top / cover no-repeat;background-position:center top;background-repeat:no-repeat;background-size:cover;"
    r = f"border-radius:{radius};" if radius else ""
    mso = f'<!--[if mso | IE]><table align="center" border="0" cellpadding="0" cellspacing="0" class="" role="presentation" style="width:{width}px;" width="{width}" bgcolor="{bg}" ><tr><td style="line-height:0px;font-size:0px;mso-line-height-rule:exactly;"><![endif]-->'
    cs = ""
    for i, (pc, items) in enumerate(columns):
        w = int(width * pc / 100)
        cs += f"""<!--[if mso | IE]>{'<table role="presentation" border="0" cellpadding="0" cellspacing="0"><tr>' if not i else '</td>'}<td class="" style="vertical-align:top;width:{w}px;" ><![endif]-->
      <div class="mj-column-per-{str(pc).replace('.', '-')} mj-outlook-group-fix" style="font-size:0px;text-align:left;direction:ltr;display:inline-block;vertical-align:top;width:100%;">
        <table border="0" cellpadding="0" cellspacing="0" role="presentation" style="vertical-align:top;" width="100%"><tbody>
{"".join(items)}
        </tbody></table>
      </div>
      """
    inner = f"""{mso}
      <div style="{'' if full else ground}{r}margin:0px auto;max-width:{width}px;">
        <table align="center" border="0" cellpadding="0" cellspacing="0" role="presentation" style="{'' if full else ground}{r}width:100%;">
          <tbody><tr><td style="{border}direction:{direction};font-size:0px;padding:{pad};text-align:center;">
            {cs}<!--[if mso | IE]></td></tr></table><![endif]-->
          </td></tr></tbody>
        </table>
      </div>
      <!--[if mso | IE]></td></tr></table><![endif]-->"""
    return f'<table align="center" border="0" cellpadding="0" cellspacing="0" role="presentation" style="background:{full};background-color:{full};width:100%;"><tbody><tr><td>{inner}</td></tr></tbody></table>\n' if full else inner + "\n"


def mj_text(html, size=13, color="#000000", align="left", lh="1", pad="10px 25px", weight="", font=MJ_FONT):
    w = f"font-weight:{weight};" if weight else ""
    return f'<tr><td align="{align}" style="font-size:0px;padding:{pad};word-break:break-word;"><div style="font-family:{font};font-size:{size}px;{w}line-height:{lh};text-align:{align};color:{color};">{html}</div></td></tr>\n'


def mj_button(text, href="https://tamta.example/go", bg="#414141", color="#ffffff", radius="3px", align="center", pad="10px 25px", inner="10px 25px", size=13):
    return f"""<tr><td align="{align}" vertical-align="middle" style="font-size:0px;padding:{pad};word-break:break-word;">
      <table border="0" cellpadding="0" cellspacing="0" role="presentation" style="border-collapse:separate;line-height:100%;"><tbody><tr>
        <td align="center" bgcolor="{bg}" role="presentation" style="border:none;border-radius:{radius};cursor:auto;mso-padding-alt:{inner};background:{bg};" valign="middle">
          <a href="{href}" style="display:inline-block;background:{bg};color:{color};font-family:{MJ_FONT};font-size:{size}px;font-weight:normal;line-height:120%;margin:0;text-decoration:none;text-transform:none;padding:{inner};mso-padding-alt:0px;border-radius:{radius};" target="_blank"> {text} </a>
        </td></tr></tbody></table></td></tr>\n"""


def mj_image(src, width, height="auto", alt="", align="center", pad="10px 25px", fluid=True, radius=""):
    r = f"border-radius:{radius};" if radius else ""
    f = ' class="mj-full-width-mobile"' if fluid else ""
    return f"""<tr><td align="{align}" style="font-size:0px;padding:{pad};word-break:break-word;">
      <table border="0" cellpadding="0" cellspacing="0" role="presentation" style="border-collapse:collapse;border-spacing:0px;"{f}><tbody><tr>
        <td style="width:{width}px;"{f}><img alt="{alt}" src="{src}" style="border:0;{r}display:block;outline:none;text-decoration:none;height:{height};width:100%;font-size:13px;" width="{width}" height="{height}"></td>
      </tr></tbody></table></td></tr>\n"""


def mj_divider(color="#000000", width="4px", pad="10px 25px", style="solid", w="100%"):
    return f'<tr><td align="center" style="font-size:0px;padding:{pad};word-break:break-word;"><p style="border-top:{style} {width} {color};font-size:1px;margin:0px auto;width:{w};"></p><!--[if mso | IE]><table align="center" border="0" cellpadding="0" cellspacing="0" style="border-top:{style} {width} {color};font-size:1px;margin:0px auto;width:550px;" role="presentation" width="550px"><tr><td style="height:0;line-height:0;"> &nbsp;</td></tr></table><![endif]--></td></tr>\n'


def mj_spacer(h):
    return f'<tr><td style="font-size:0px;word-break:break-word;"><div style="height:{h}px;line-height:{h}px;">&#8202;</div></td></tr>\n'


def mj_social(names, host="img.tamta.example", mode="horizontal"):
    s = '<tr><td align="center" style="font-size:0px;padding:10px 25px;word-break:break-word;"><!--[if mso | IE]><table align="center" border="0" cellpadding="0" cellspacing="0" role="presentation"><tr><![endif]-->'
    for n, label in names:
        s += f"""<!--[if mso | IE]><td><![endif]--><table align="center" border="0" cellpadding="0" cellspacing="0" role="presentation" style="float:none;display:inline-table;"><tbody><tr>
          <td style="padding:4px;vertical-align:middle;"><table border="0" cellpadding="0" cellspacing="0" role="presentation" style="border-radius:3px;width:20px;"><tbody><tr>
            <td style="font-size:0;height:20px;vertical-align:middle;width:20px;"><a href="https://social.example/{n}" target="_blank"><img alt="{n}" height="20" src="https://{host}/m/social-{n}.png" style="border-radius:3px;display:block;" width="20"></a></td></tr></tbody></table></td>
          {f'<td style="vertical-align:middle;padding:4px 4px 4px 0;"><a href="https://social.example/{n}" style="color:#333333;font-size:13px;font-family:{MJ_FONT};line-height:22px;text-decoration:none;" target="_blank"> {label} </a></td>' if label else ''}</tr></tbody></table><!--[if mso | IE]></td><![endif]-->"""
    return s + "<!--[if mso | IE]></tr></table><![endif]--></td></tr>\n"


def mj_table(rows, size=13):
    return f'<tr><td align="left" style="font-size:0px;padding:10px 25px;word-break:break-word;"><table cellpadding="0" cellspacing="0" width="100%" border="0" style="color:#000000;font-family:{MJ_FONT};font-size:{size}px;line-height:22px;table-layout:auto;width:100%;border:none;">{rows}</table></td></tr>\n'


# ── Foundation for Emails (Inky, inlined) ───────────────────────
F_TD = "-moz-hyphens:auto;-webkit-hyphens:auto;Margin:0;border-collapse:collapse!important;color:#0a0a0a;font-family:Helvetica,Arial,sans-serif;font-size:16px;font-weight:400;hyphens:auto;line-height:1.3;margin:0;padding:0;text-align:left;vertical-align:top;word-wrap:break-word"
F_TB = "border-collapse:collapse;border-spacing:0;padding:0;text-align:left;vertical-align:top"
F_TH = "Margin:0 auto;color:#0a0a0a;font-family:Helvetica,Arial,sans-serif;font-size:16px;font-weight:400;line-height:1.3;margin:0 auto;padding:0;padding-bottom:16px;padding-left:{l}px;padding-right:{r}px;text-align:left;width:{w}px"
F_SHEET = """@media only screen{html{min-height:100%;background:#f3f3f3}}@media only screen and (max-width:596px){.small-float-center{margin:0 auto!important;float:none!important;text-align:center!important}.small-text-center{text-align:center!important}}
@media only screen and (max-width:596px){table.body table.container .hide-for-large{display:table!important;width:auto!important;overflow:visible!important}table.body table.container .show-for-large{display:none!important;width:0;mso-hide:all;overflow:hidden}
table.body img{width:auto;height:auto}table.body center{min-width:0!important}table.body .container{width:95%!important}table.body .column,table.body .columns{height:auto!important;-moz-box-sizing:border-box;-webkit-box-sizing:border-box;box-sizing:border-box;padding-left:16px!important;padding-right:16px!important}
table.body .column .column,table.body .columns .columns{padding-left:0!important;padding-right:0!important}td.small-6,th.small-6{display:inline-block!important;width:50%!important}td.small-12,th.small-12{display:inline-block!important;width:100%!important}table.menu{width:100%!important}table.menu td,table.menu th{width:auto!important;display:inline-block!important}table.button.expand,table.button.expanded{width:100%!important}}"""


def foundation(rows, bg="#f3f3f3", ground="#fefefe", pre=""):
    return f"""<!DOCTYPE html PUBLIC "-//W3C//DTD XHTML 1.0 Strict//EN" "http://www.w3.org/TR/xhtml1/DTD/xhtml1-strict.dtd"><html xmlns="http://www.w3.org/1999/xhtml" lang="en" xml:lang="en"><head><meta http-equiv="Content-Type" content="text/html; charset=utf-8"><meta name="viewport" content="width=device-width"><title></title><style>{F_SHEET}</style></head>
<body style="-moz-box-sizing:border-box;-ms-text-size-adjust:100%;-webkit-box-sizing:border-box;-webkit-text-size-adjust:100%;Margin:0;background:{bg}!important;box-sizing:border-box;color:#0a0a0a;font-family:Helvetica,Arial,sans-serif;font-size:16px;font-weight:400;line-height:1.3;margin:0;min-width:100%;padding:0;text-align:left;width:100%!important">
<span class="preheader" style="color:{bg};display:none!important;font-size:1px;line-height:1px;max-height:0;max-width:0;mso-hide:all!important;opacity:0;overflow:hidden;visibility:hidden">{pre}</span>
<table class="body" style="Margin:0;background:{bg}!important;border-collapse:collapse;border-spacing:0;color:#0a0a0a;font-family:Helvetica,Arial,sans-serif;font-size:16px;font-weight:400;height:100%;line-height:1.3;margin:0;padding:0;text-align:left;vertical-align:top;width:100%"><tr style="padding:0;text-align:left;vertical-align:top"><td class="center" align="center" valign="top" style="{F_TD}"><center data-parsed="" style="min-width:580px;width:100%">
<table align="center" class="container float-center" style="Margin:0 auto;background:{ground};border-collapse:collapse;border-spacing:0;float:none;margin:0 auto;padding:0;text-align:center;vertical-align:top;width:580px"><tbody><tr style="padding:0;text-align:left;vertical-align:top"><td style="{F_TD}">
{"".join(rows)}
</td></tr></tbody></table></center></td></tr></table>
<!-- prevent Gmail on iOS font size manipulation -->
<div style="display:none;white-space:nowrap;font:15px courier;line-height:0">&nbsp; &nbsp; &nbsp; &nbsp; &nbsp; &nbsp; &nbsp; &nbsp; &nbsp; &nbsp; &nbsp;</div></body></html>"""


def f_row(cols):
    """cols: [(twelfths, html)]"""
    out, n = "", len(cols)
    for i, (t, h) in enumerate(cols):
        l, r = 16 if i == 0 else 8, 16 if i == n - 1 else 8
        w = 580 * t // 12 - l - r
        c = f"small-12 large-{t} columns{' first' if i == 0 else ''}{' last' if i == n - 1 else ''}"
        out += f'<th class="{c}" style="{F_TH.format(l=l, r=r, w=w)}"><table style="{F_TB};width:100%"><tr style="padding:0;text-align:left;vertical-align:top"><th style="Margin:0;color:#0a0a0a;font-family:Helvetica,Arial,sans-serif;font-size:16px;font-weight:400;line-height:1.3;margin:0;padding:0;text-align:left">{h}</th>{"<th class=expander style=padding:0!important;visibility:hidden;width:0></th>" if t == 12 else ""}</tr></table></th>'
    return f'<table class="row" style="{F_TB};display:table;position:relative;width:100%"><tbody><tr style="padding:0;text-align:left;vertical-align:top">{out}</tr></tbody></table>\n'


def f_spacer(h):
    return f'<table class="spacer" style="{F_TB};width:100%"><tbody><tr style="padding:0;text-align:left;vertical-align:top"><td height="{h}px" style="-moz-hyphens:auto;Margin:0;border-collapse:collapse!important;color:#0a0a0a;font-family:Helvetica,Arial,sans-serif;font-size:{h}px;font-weight:400;hyphens:auto;line-height:{h}px;margin:0;mso-line-height-rule:exactly;padding:0;text-align:left;vertical-align:top;word-wrap:normal">&#xA0;</td></tr></tbody></table>\n'


def f_p(t, more=""): return f'<p style="Margin:0;Margin-bottom:10px;color:#0a0a0a;font-family:Helvetica,Arial,sans-serif;font-size:16px;font-weight:400;line-height:1.3;margin:0;margin-bottom:10px;padding:0;text-align:left;{more}">{t}</p>'
def f_h(n, t, more=""): return f'<h{n} style="Margin:0;Margin-bottom:10px;color:inherit;font-family:Helvetica,Arial,sans-serif;font-size:{ {1: 34, 2: 30, 3: 28, 4: 24, 5: 20, 6: 18}[n]}px;font-weight:400;line-height:1.3;margin:0;margin-bottom:10px;padding:0;text-align:left;word-wrap:normal;{more}">{t}</h{n}>'


def f_button(t, bg="#2199e8", kind="", href="https://halden.example/go"):
    exp = "width:100%!important;" if "expand" in kind else ""
    return f'<table class="button {kind}" style="Margin:0 0 16px 0;border-collapse:collapse;border-spacing:0;margin:0 0 16px 0;padding:0;text-align:left;vertical-align:top;{exp or "width:auto!important"}"><tr style="padding:0;text-align:left;vertical-align:top"><td style="{F_TD}"><table style="{F_TB};width:100%"><tr style="padding:0;text-align:left;vertical-align:top"><td style="-moz-hyphens:auto;Margin:0;background:{bg};border:2px solid {bg};border-collapse:collapse!important;color:#fefefe;font-family:Helvetica,Arial,sans-serif;font-size:16px;font-weight:400;hyphens:auto;line-height:1.3;margin:0;padding:0;text-align:left;vertical-align:top;word-wrap:break-word"><a href="{href}" style="Margin:0;border:0 solid {bg};border-radius:3px;color:#fefefe;display:inline-block;font-family:Helvetica,Arial,sans-serif;font-size:16px;font-weight:700;line-height:1.3;margin:0;padding:8px 16px 8px 16px;text-align:{"center" if exp else "left"};text-decoration:none;{"width:100%;padding-left:0;padding-right:0;" if exp else ""}">{t}</a></td></tr></table></td></tr></table>'


def f_callout(html, bg="#fefefe", line="#cbcbcb", ink="#0a0a0a"):
    return f'<table class="callout" style="Margin-bottom:16px;border-collapse:collapse;border-spacing:0;margin-bottom:16px;padding:0;text-align:left;vertical-align:top;width:100%"><tr style="padding:0;text-align:left;vertical-align:top"><th class="callout-inner" style="Margin:0;background:{bg};border:1px solid {line};color:{ink};font-family:Helvetica,Arial,sans-serif;font-size:16px;font-weight:400;line-height:1.3;margin:0;padding:10px;text-align:left;width:100%">{html}</th><th class="expander" style="padding:0!important;visibility:hidden;width:0"></th></tr></table>'


# ── Mailchimp, the classic editor ───────────────────────────────
MC_SHEET = """p{margin:10px 0;padding:0;}table{border-collapse:collapse;}h1,h2,h3,h4,h5,h6{display:block;margin:0;padding:0;}img,a img{border:0;height:auto;outline:none;text-decoration:none;}
body,#bodyTable,#bodyCell{height:100%;margin:0;padding:0;width:100%;}.mcnPreviewText{display:none !important;}#outlook a{padding:0;}img{-ms-interpolation-mode:bicubic;}table{mso-table-lspace:0pt;mso-table-rspace:0pt;}.ReadMsgBody{width:100%;}.ExternalClass{width:100%;}
p,a,li,td,blockquote{mso-line-height-rule:exactly;}a[href^=tel],a[href^=sms]{color:inherit;cursor:default;text-decoration:none;}p,a,li,td,body,table,blockquote{-ms-text-size-adjust:100%;-webkit-text-size-adjust:100%;}
a[x-apple-data-detectors]{color:inherit !important;text-decoration:none !important;font-size:inherit !important;}#bodyCell{padding:10px;}.templateContainer{max-width:600px !important;}a.mcnButton{display:block;}.mcnImage,.mcnRetinaImage{vertical-align:bottom;}
.mcnTextContent{word-break:break-word;}.mcnTextContent img{height:auto !important;}.mcnDividerBlock{table-layout:fixed !important;}
/* @tab Page @section Background Style @tip Set the background color and top border for your email. */
body,#bodyTable{/*@editable*/background-color:#FAFAFA;}#bodyCell{/*@editable*/border-top:0;}.templateContainer{/*@editable*/border:0;}
h1{/*@editable*/color:#202020;/*@editable*/font-family:Helvetica;/*@editable*/font-size:26px;/*@editable*/font-style:normal;/*@editable*/font-weight:bold;/*@editable*/line-height:125%;/*@editable*/letter-spacing:normal;/*@editable*/text-align:left;}
h2{color:#202020;font-family:Helvetica;font-size:22px;font-weight:bold;line-height:125%;text-align:left;}h3{color:#202020;font-family:Helvetica;font-size:20px;font-weight:bold;line-height:125%;text-align:left;}h4{color:#202020;font-family:Helvetica;font-size:18px;font-weight:bold;line-height:125%;text-align:left;}
#templatePreheader{background-color:#FAFAFA;background-image:none;background-repeat:no-repeat;background-position:center;background-size:cover;border-top:0;border-bottom:0;padding-top:9px;padding-bottom:9px;}
#templatePreheader .mcnTextContent,#templatePreheader .mcnTextContent p{color:#656565;font-family:Helvetica;font-size:12px;line-height:150%;text-align:left;}#templatePreheader .mcnTextContent a{color:#656565;font-weight:normal;text-decoration:underline;}
#templateHeader{background-color:#FFFFFF;border-top:0;border-bottom:0;padding-top:9px;padding-bottom:0;}#templateHeader .mcnTextContent,#templateHeader .mcnTextContent p{color:#202020;font-family:Helvetica;font-size:16px;line-height:150%;text-align:left;}
#templateBody{background-color:#FFFFFF;border-top:0;border-bottom:2px solid #EAEAEA;padding-top:0;padding-bottom:9px;}#templateBody .mcnTextContent,#templateBody .mcnTextContent p{color:#202020;font-family:Helvetica;font-size:16px;line-height:150%;text-align:left;}#templateBody .mcnTextContent a{color:#007C89;font-weight:normal;text-decoration:underline;}
#templateFooter{background-color:#FAFAFA;border-top:0;border-bottom:0;padding-top:9px;padding-bottom:9px;}#templateFooter .mcnTextContent,#templateFooter .mcnTextContent p{color:#656565;font-family:Helvetica;font-size:12px;line-height:150%;text-align:center;}
@media only screen and (min-width:768px){.templateContainer{width:600px !important;}}@media only screen and (max-width: 480px){body,table,td,p,a,li,blockquote{-webkit-text-size-adjust:none !important;}}@media only screen and (max-width: 480px){body{width:100% !important;min-width:100% !important;}}
@media only screen and (max-width: 480px){.mcnImage{width:100% !important;}}@media only screen and (max-width: 480px){.mcnCaptionTopContent,.mcnTextContentContainer,.mcnImageGroupContentContainer,.mcnCaptionLeftTextContentContainer,.mcnImageCardLeftTextContentContainer{max-width:100% !important;width:100% !important;}}
@media only screen and (max-width: 480px){.mcnTextContent,.mcnBoxedTextContentColumn{padding-right:18px !important;padding-left:18px !important;}}@media only screen and (max-width: 480px){h1{font-size:22px !important;line-height:125% !important;}}"""


def mailchimp(header, content, footer=None, pre="", sheet=""):
    footer = footer or mc_text('<em>Copyright © 2026 Norberg Books, All rights reserved.</em><br><br>Want to change how you receive these emails?<br>You can <a href="https://norberg.us2.list-manage.example/profile?u=1">update your preferences</a> or <a href="https://norberg.us2.list-manage.example/unsubscribe?u=1">unsubscribe from this list</a>.')
    def zone(i, h): return f'<tr><td valign="top" id="template{i}">{h}</td></tr>\n'
    return f"""<!doctype html>
<html xmlns="http://www.w3.org/1999/xhtml" xmlns:v="urn:schemas-microsoft-com:vml" xmlns:o="urn:schemas-microsoft-com:office:office">
<head>
<!-- NAME: 1 COLUMN -->
<!--[if gte mso 15]><xml><o:OfficeDocumentSettings><o:AllowPNG/><o:PixelsPerInch>96</o:PixelsPerInch></o:OfficeDocumentSettings></xml><![endif]-->
<meta charset="UTF-8"><meta http-equiv="X-UA-Compatible" content="IE=edge"><meta name="viewport" content="width=device-width, initial-scale=1"><title>*|MC:SUBJECT|*</title>
<style type="text/css">{MC_SHEET}{sheet}</style></head>
<body>
<!--*|IF:MC_PREVIEW_TEXT|*--><!--[if !gte mso 9]><!----><span class="mcnPreviewText" style="display:none; font-size:0px; line-height:0px; max-height:0px; max-width:0px; opacity:0; overflow:hidden; visibility:hidden; mso-hide:all;">{pre}</span><!--<![endif]--><!--*|END:IF|*-->
<center><table align="center" border="0" cellpadding="0" cellspacing="0" height="100%" width="100%" id="bodyTable"><tr><td align="center" valign="top" id="bodyCell">
<!-- BEGIN TEMPLATE // --><!--[if (gte mso 9)|(IE)]><table align="center" border="0" cellspacing="0" cellpadding="0" width="600" style="width:600px;"><tr><td align="center" valign="top" width="600" style="width:600px;"><![endif]-->
<table border="0" cellpadding="0" cellspacing="0" width="100%" class="templateContainer">
{zone("Preheader", mc_text('<a href="https://mailchi.example/view" target="_blank">View this email in your browser</a>', "center"))}{zone("Header", header)}{zone("Body", content)}{zone("Footer", footer)}
</table><!--[if (gte mso 9)|(IE)]></td></tr></table><![endif]--><!-- // END TEMPLATE --></td></tr></table></center>
<img src="https://norberg.us2.list-manage.example/track/open.php?u=1&id=2&e=3" height="1" width="1" alt=""></body></html>"""


def mc_text(html, align="", style=""):
    a = f"text-align: {align};" if align else ""
    return f"""<table border="0" cellpadding="0" cellspacing="0" width="100%" class="mcnTextBlock" style="min-width:100%;"><tbody class="mcnTextBlockOuter"><tr><td valign="top" class="mcnTextBlockInner" style="padding-top:9px;">
<!--[if mso]><table align="left" border="0" cellspacing="0" cellpadding="0" width="100%" style="width:100%;"><tr><![endif]--><!--[if mso]><td valign="top" width="600" style="width:600px;"><![endif]-->
<table align="left" border="0" cellpadding="0" cellspacing="0" style="max-width:100%; min-width:100%;" width="100%" class="mcnTextContentContainer"><tbody><tr><td valign="top" class="mcnTextContent" style="padding-top:0; padding-right:18px; padding-bottom:9px; padding-left:18px;{a}{style}">{html}</td></tr></tbody></table>
<!--[if mso]></td><![endif]--><!--[if mso]></tr></table><![endif]--></td></tr></tbody></table>"""


def mc_image(src, width=564, max_w=1128, align="left", alt=""):
    return f"""<table border="0" cellpadding="0" cellspacing="0" width="100%" class="mcnImageBlock" style="min-width:100%;"><tbody class="mcnImageBlockOuter"><tr><td valign="top" style="padding:9px" class="mcnImageBlockInner">
<table align="left" width="100%" border="0" cellpadding="0" cellspacing="0" class="mcnImageContentContainer" style="min-width:100%;"><tbody><tr><td class="mcnImageContent" valign="top" style="padding-right: 9px; padding-left: 9px; padding-top: 0; padding-bottom: 0; text-align:{align};">
<img align="{align}" alt="{alt}" src="{src}" width="{width}" style="max-width:{max_w}px; padding-bottom: 0; display: inline !important; vertical-align: bottom;" class="mcnImage"></td></tr></tbody></table></td></tr></tbody></table>"""


def mc_button(text, bg="#007C89", radius=4, full=False):
    return f"""<table border="0" cellpadding="0" cellspacing="0" width="100%" class="mcnButtonBlock" style="min-width:100%;"><tbody class="mcnButtonBlockOuter"><tr><td style="padding-top:0; padding-right:18px; padding-bottom:18px; padding-left:18px;" valign="top" align="center" class="mcnButtonBlockInner">
<table border="0" cellpadding="0" cellspacing="0" {'width="100%"' if full else ''} class="mcnButtonContentContainer" style="border-collapse: separate !important;border-radius: {radius}px;background-color: {bg};"><tbody><tr><td align="center" valign="middle" class="mcnButtonContent" style="font-family: Arial; font-size: 16px; padding: 18px;">
<a class="mcnButton " title="{text}" href="https://norberg.example/go" target="_blank" style="font-weight: bold;letter-spacing: normal;line-height: 100%;text-align: center;text-decoration: none;color: #FFFFFF;">{text}</a></td></tr></tbody></table></td></tr></tbody></table>"""


def mc_divider(color="#EAEAEA", w=2, style="solid"):
    return f'<table border="0" cellpadding="0" cellspacing="0" width="100%" class="mcnDividerBlock" style="min-width:100%;"><tbody class="mcnDividerBlockOuter"><tr><td class="mcnDividerBlockInner" style="min-width:100%; padding:18px;"><table class="mcnDividerContent" border="0" cellpadding="0" cellspacing="0" width="100%" style="min-width: 100%;border-top: {w}px {style} {color};"><tbody><tr><td><span></span></td></tr></tbody></table></td></tr></tbody></table>'


def mc_group(items):  # pictures side by side, floated tables
    cells = "".join(f'<table align="left" width="273" border="0" cellpadding="0" cellspacing="0" class="mcnImageGroupContentContainer"><tbody><tr><td class="mcnImageGroupContent" valign="top" style="padding-left: 9px; padding-top: 0; padding-bottom: 0;"><img alt="" src="{s}" width="264" style="max-width:600px; padding-bottom: 0;" class="mcnImage"></td></tr></tbody></table>' for s in items)
    return f'<table border="0" cellpadding="0" cellspacing="0" width="100%" class="mcnImageGroupBlock"><tbody class="mcnImageGroupBlockOuter"><tr><td valign="top" style="padding:9px" class="mcnImageGroupBlockInner">{cells}</td></tr></tbody></table>'


def mc_card(src, html, side="Left"):
    return f"""<table border="0" cellpadding="0" cellspacing="0" width="100%" class="mcnCaptionBlock"><tbody class="mcnCaptionBlockOuter"><tr><td class="mcnCaptionBlockInner" valign="top" style="padding:9px;">
<table border="0" cellpadding="0" cellspacing="0" class="mcnCaption{side}ContentOuter" width="100%"><tbody><tr><td valign="top" class="mcnCaption{side}ContentInner" style="padding:0 9px ;">
<table align="{'right' if side == 'Left' else 'left'}" border="0" cellpadding="0" cellspacing="0" class="mcnCaptionLeftImageContentContainer" width="176"><tbody><tr><td class="mcnCaptionLeftImageContent" align="center" valign="top"><img alt="" src="{src}" width="176" style="max-width:600px;" class="mcnImage"></td></tr></tbody></table>
<table class="mcnCaptionLeftTextContentContainer" align="{'left' if side == 'Left' else 'right'}" border="0" cellpadding="0" cellspacing="0" width="352"><tbody><tr><td valign="top" class="mcnTextContent">{html}</td></tr></tbody></table>
</td></tr></tbody></table></td></tr></tbody></table>"""


# ── SendGrid design editor ──────────────────────────────────────
def sendgrid(modules, bg="#f5f5f5", ground="#ffffff"):
    return f"""<!DOCTYPE html PUBLIC "-//W3C//DTD XHTML 1.0 Strict//EN" "http://www.w3.org/TR/xhtml1/DTD/xhtml1-strict.dtd">
<html data-editor-version="2" class="sg-campaigns" xmlns="http://www.w3.org/1999/xhtml"><head><meta http-equiv="Content-Type" content="text/html; charset=utf-8"><meta name="viewport" content="width=device-width, initial-scale=1, minimum-scale=1, maximum-scale=1"><!--[if !mso]><!--><meta http-equiv="X-UA-Compatible" content="IE=Edge"><!--<![endif]-->
<!--[if (gte mso 9)|(IE)]><xml><o:OfficeDocumentSettings><o:AllowPNG/><o:PixelsPerInch>96</o:PixelsPerInch></o:OfficeDocumentSettings></xml><![endif]--><!--[if (gte mso 9)|(IE)]><style type="text/css">body {{width: 600px;margin: 0 auto;}} table {{border-collapse: collapse;}} table, td {{mso-table-lspace: 0pt;mso-table-rspace: 0pt;}} img {{-ms-interpolation-mode: bicubic;}}</style><![endif]-->
<style type="text/css">body, p, div {{ font-family: arial,helvetica,sans-serif; font-size: 14px; }} body {{ color: #000000; }} body a {{ color: #1188E6; text-decoration: none; }} p {{ margin: 0; padding: 0; }} table.wrapper {{ width:100% !important; table-layout: fixed; -webkit-font-smoothing: antialiased; -webkit-text-size-adjust: 100%; -moz-text-size-adjust: 100%; -ms-text-size-adjust: 100%; }} img.max-width {{ max-width: 100% !important; }}
.column.of-2 {{ width: 50%; }} .column.of-3 {{ width: 33.333%; }} .column.of-4 {{ width: 25%; }} ul ul ul ul {{ list-style-type: disc !important; }} ol ol {{ list-style-type: lower-roman !important; }}
@media screen and (max-width:480px) {{ .preheader .rightColumnContent, .footer .rightColumnContent {{ text-align: left !important; }} table.wrapper-mobile {{ width: 100% !important; table-layout: fixed; }} img.max-width {{ height: auto !important; max-width: 100% !important; }} a.bulletproof-button {{ display: block !important; width: auto !important; font-size: 80%; padding-left: 0 !important; padding-right: 0 !important; }} .columns {{ width: 100% !important; }} .column {{ display: block !important; width: 100% !important; padding-left: 0 !important; padding-right: 0 !important; margin-left: 0 !important; margin-right: 0 !important; }} }}</style></head>
<body><center class="wrapper" data-link-color="#1188E6" data-body-style="font-size:14px; font-family:arial,helvetica,sans-serif; color:#000000; background-color:{bg};"><div class="webkit"><table cellpadding="0" cellspacing="0" border="0" width="100%" class="wrapper" bgcolor="{bg}"><tr><td valign="top" bgcolor="{bg}" width="100%"><table width="100%" role="content-container" class="outer" align="center" cellpadding="0" cellspacing="0" border="0"><tr><td width="100%"><table width="100%" cellpadding="0" cellspacing="0" border="0"><tr><td>
<!--[if mso]><center><table><tr><td width="600"><![endif]--><table width="100%" cellpadding="0" cellspacing="0" border="0" style="width:100%; max-width:600px;" align="center"><tr><td role="modules-container" style="padding:0px 0px 0px 0px; color:#000000; text-align:left;" bgcolor="{ground}" width="100%" align="left">
{"".join(modules)}
</td></tr></table><!--[if mso]></td></tr></table></center><![endif]--></td></tr></table></td></tr></table></td></tr></table></div></center></body></html>"""


def sg_text(html, pad="18px 0px 18px 0px", bg="", lh=22):
    return f'<table class="module" role="module" data-type="text" border="0" cellpadding="0" cellspacing="0" width="100%" style="table-layout: fixed;"><tbody><tr><td style="padding:{pad}; line-height:{lh}px; text-align:inherit;{f" background-color:{bg};" if bg else ""}" height="100%" valign="top" bgcolor="{bg}" role="module-content"><div>{html}<div></div></div></td></tr></tbody></table>\n'
def sg_image(src, w, pad="0px 0px 0px 0px", align="center", h=""):
    return f'<table class="wrapper" role="module" data-type="image" border="0" cellpadding="0" cellspacing="0" width="100%" style="table-layout: fixed;"><tbody><tr><td style="font-size:6px; line-height:10px; padding:{pad};" valign="top" align="{align}"><img class="max-width" border="0" style="display:block; color:#000000; text-decoration:none; font-family:Helvetica, arial, sans-serif; font-size:16px; max-width:100% !important; width:100%; height:auto !important;" width="{w}" alt="" data-proportionally-constrained="true" data-responsive="true" src="{src}"{f" height={h}" if h else ""}></td></tr></tbody></table>\n'
def sg_button(t, bg="#333333", ink="#ffffff", radius=6, pad="0px 0px 0px 0px"):
    return f'<table border="0" cellpadding="0" cellspacing="0" class="module" data-role="module-button" data-type="button" role="module" style="table-layout:fixed;" width="100%"><tbody><tr><td align="center" bgcolor="" class="outer-td" style="padding:{pad};"><table border="0" cellpadding="0" cellspacing="0" class="wrapper-mobile" style="text-align:center;"><tbody><tr><td align="center" bgcolor="{bg}" class="inner-td" style="border-radius:{radius}px; font-size:16px; text-align:center; background-color:inherit;"><a href="https://ostrava.example/go" style="background-color:{bg}; border:1px solid {bg}; border-color:{bg}; border-radius:{radius}px; border-width:1px; color:{ink}; display:inline-block; font-size:14px; font-weight:normal; letter-spacing:0px; line-height:normal; padding:12px 18px 12px 18px; text-align:center; text-decoration:none; border-style:solid;" target="_blank">{t}</a></td></tr></tbody></table></td></tr></tbody></table>\n'
def sg_columns(cells, pad="0px 20px 0px 20px", bg="#FFFFFF"):
    n = len(cells); w = (600 - 40) // n
    return f'<table border="0" cellpadding="0" cellspacing="0" align="center" width="100%" role="module" data-type="columns" style="padding:{pad};" bgcolor="{bg}" data-distribution="{",".join("1" * n)}"><tbody><tr role="module-content"><td height="100%" valign="top">' + "".join(f'<table width="{w}" style="width:{w}px; border-spacing:0; border-collapse:collapse; margin:0px 0px 0px 0px;" cellpadding="0" cellspacing="0" align="left" border="0" bgcolor="" class="column column-{i}"><tbody><tr><td style="padding:0px;margin:0px;border-spacing:0;">{c}</td></tr></tbody></table>' for i, c in enumerate(cells)) + "</td></tr></tbody></table>\n"
def sg_divider(c="#dddddd", h=1, pad="0px 40px 0px 40px"):
    return f'<table class="module" role="module" data-type="divider" border="0" cellpadding="0" cellspacing="0" width="100%" style="table-layout: fixed;"><tbody><tr><td style="padding:{pad};" role="module-content" height="100%" valign="top" bgcolor=""><table border="0" cellpadding="0" cellspacing="0" align="center" width="100%" height="{h}px" style="line-height:{h}px; font-size:{h}px;"><tbody><tr><td style="padding:0px 0px {h}px 0px;" bgcolor="{c}"></td></tr></tbody></table></td></tr></tbody></table>\n'
def sg_spacer(h): return f'<table class="module" role="module" data-type="spacer" border="0" cellpadding="0" cellspacing="0" width="100%" style="table-layout: fixed;"><tbody><tr><td style="padding:0px 0px {h}px 0px;" role="module-content" bgcolor=""></td></tr></tbody></table>\n'


# ── Klaviyo ─────────────────────────────────────────────────────
def klaviyo(rows, bg="#f7f7f7"):
    return f"""<!DOCTYPE html PUBLIC "-//W3C//DTD XHTML 1.0 Transitional//EN" "http://www.w3.org/TR/xhtml1/DTD/xhtml1-transitional.dtd"><html xmlns="http://www.w3.org/1999/xhtml" xmlns:o="urn:schemas-microsoft-com:office:office" xmlns:v="urn:schemas-microsoft-com:vml"><head><title></title><!--[if !mso]><!--><meta content="IE=edge" http-equiv="X-UA-Compatible"/><!--<![endif]--><meta content="text/html; charset=utf-8" http-equiv="Content-Type"/><meta content="width=device-width, initial-scale=1" name="viewport"/>
<!--[if mso]><style type="text/css">.ogf {{width:100% !important;}}</style><![endif]--><!--[if !mso]><!--><style>@import url("https://static.klaviyo.example/custom-fonts/api/v1/company-fonts/css/X?display=swap");</style><!--<![endif]-->
<style type="text/css">#outlook a {{padding:0}} body {{margin:0;padding:0;-webkit-text-size-adjust:100%;-ms-text-size-adjust:100%}} table,td {{border-collapse:collapse;mso-table-lspace:0pt;mso-table-rspace:0pt}} img {{border:0;height:auto;line-height:100%;outline:none;text-decoration:none;-ms-interpolation-mode:bicubic}} p {{display:block;margin:13px 0}} @media only screen and (min-width:480px) {{ .mj-column-per-100 {{width:100% !important;max-width:100%}} .kl-column {{}} }} @media only screen and (max-width:480px) {{ div.kl-row.colstack div.kl-column {{display:block !important;width:100% !important}} .hlb-subblk td.pd {{padding:0 0 10px !important}} td.hlb-wrapper {{padding:20px !important}} .kl-text>div,.kl-table-subblock div,.kl-split-subblock>div {{font-size:14px !important;line-height:1.3 !important}} }}
h1 {{color:#222;font-family:"Helvetica Neue",Arial;font-size:40px;font-weight:400;line-height:1.1;margin:0 0 .5em;text-align:left}} h2 {{color:#222;font-family:"Helvetica Neue",Arial;font-size:32px;font-weight:700;line-height:1.1;margin:0 0 .5em}} h3 {{color:#222;font-family:"Helvetica Neue",Arial;font-size:24px;line-height:1.1;margin:0 0 .5em}} p {{margin:0 0 1em}} a {{color:#197bbd;text-decoration:underline}} .kl-hlb-stack {{display:block}} @media only screen and (max-width:480px) {{ .hlb-logo {{padding-bottom:10px !important}} }}</style></head>
<body style="word-spacing:normal;background-color:{bg};"><div class="root-container" id="bodyTable" style="background-color:{bg};"><div class="root-container-spacing" style="padding-top:20px;padding-bottom:20px">
<table align="center" border="0" cellpadding="0" cellspacing="0" class="kl-section" role="presentation" style="width:100%;"><tbody><tr><td><!--[if mso | IE]><table align="center" border="0" cellpadding="0" cellspacing="0" class="kl-section-outlook" style="width:600px;" width="600" ><tr><td style="line-height:0px;font-size:0px;mso-line-height-rule:exactly;"><![endif]-->
<div style="margin:0px auto;max-width:600px;"><table align="center" border="0" cellpadding="0" cellspacing="0" role="presentation" style="width:100%;"><tbody><tr><td style="direction:ltr;font-size:0px;padding:0px;text-align:center;">
{"".join(rows)}
</td></tr></tbody></table></div><!--[if mso | IE]></td></tr></table><![endif]--></td></tr></tbody></table></div></div></body></html>"""


def kl_row(cols, bg="#ffffff", pad="20px 0"):
    n = len(cols)
    return f'<div class="content-padding"><table border="0" cellpadding="0" cellspacing="0" role="presentation" style="background:{bg};background-color:{bg};width:100%"><tbody><tr><td style="direction:ltr;font-size:0px;padding:{pad};text-align:center;"><div class="kl-row colstack" style="display:table;table-layout:fixed;width:100%;">' + "".join(
        f'<div class="kl-column" style="display:table-cell;vertical-align:top;width:{100 / n:.4f}%;"><div class="mj-column-per-100 mj-outlook-group-fix component-wrapper kl-text-table-layout" style="font-size:0px;text-align:left;direction:ltr;vertical-align:top;width:100%;"><table border="0" cellpadding="0" cellspacing="0" role="presentation" width="100%"><tbody>{c}</tbody></table></div></div>' for c in cols) + "</div></td></tr></tbody></table></div>\n"
def kl_text(h, pad="9px 18px", size=14, align="left", color="#222427", font="'Helvetica Neue',Arial"): return f'<tr><td align="{align}" class="kl-text" style="font-size:0px;padding:{pad};word-break:break-word;"><div style="font-family:{font};font-size:{size}px;font-style:normal;font-weight:400;letter-spacing:0px;line-height:1.3;text-align:{align};color:{color};">{h}</div></td></tr>'
def kl_image(src, w, pad="0"): return f'<tr><td class="kl-image" style="font-size:0px;word-break:break-word;"><table border="0" cellpadding="0" cellspacing="0" style="border-collapse:separate;" width="100%"><tbody><tr><td align="center" class="kl-img-base-auto-width" style="border:0;padding:{pad};width:{w}px;" valign="top"><a href="https://solveig.example/shop"><img src="{src}" style="display:block;outline:none;text-decoration:none;height:auto;font-size:13px;width:100%;max-width:{w}px" width="{w}"/></a></td></tr></tbody></table></td></tr>'
def kl_button(t, bg="#000", radius=5): return f'<tr><td align="center" class="kl-button" style="font-size:0px;padding:9px 18px;word-break:break-word;"><table border="0" cellpadding="0" cellspacing="0" role="presentation" style="border-collapse:separate;line-height:100%;"><tbody><tr><td align="center" bgcolor="{bg}" role="presentation" style="border:none;border-radius:{radius}px;cursor:auto;font-style:Normal;mso-padding-alt:15px 30px;background:{bg};" valign="middle"><a href="https://solveig.example/shop" style="color:#FFF; display:inline-block;background:{bg};font-family:\'Helvetica Neue\',Arial;font-size:16px;font-weight:bold;line-height:100%;margin:0;text-decoration:none;text-transform:none;padding:15px 30px;mso-padding-alt:0px;border-radius:{radius}px;" target="_blank">{t}</a></td></tr></tbody></table></td></tr>'


# ── Word and Outlook ────────────────────────────────────────────
WORD_SHEET = """<!--
/* Font Definitions */
@font-face {font-family:"Cambria Math"; panose-1:2 4 5 3 5 4 6 3 2 4;}
@font-face {font-family:Calibri; panose-1:2 15 5 2 2 2 4 3 2 4;}
@font-face {font-family:Aptos; panose-1:2 11 0 4 2 2 2 2 2 4;}
/* Style Definitions */
p.MsoNormal, li.MsoNormal, div.MsoNormal {margin:0cm; font-size:11.0pt; font-family:"Calibri",sans-serif; mso-ligatures:standardcontextual; mso-fareast-language:EN-US;}
a:link, span.MsoHyperlink {mso-style-priority:99; color:#0563C1; text-decoration:underline;}
p.MsoListParagraph, li.MsoListParagraph, div.MsoListParagraph {mso-style-priority:34; margin-top:0cm; margin-right:0cm; margin-bottom:0cm; margin-left:36.0pt; font-size:11.0pt; font-family:"Calibri",sans-serif;}
h1 {mso-style-priority:9; mso-style-link:"Heading 1 Char"; margin-top:12.0pt; margin-right:0cm; margin-bottom:0cm; margin-left:0cm; page-break-after:avoid; font-size:16.0pt; font-family:"Calibri Light",sans-serif; color:#2F5496; font-weight:normal;}
span.EmailStyle17 {mso-style-type:personal-compose; font-family:"Calibri",sans-serif; color:windowtext;}
.MsoChpDefault {mso-style-type:export-only; font-family:"Calibri",sans-serif; mso-fareast-language:EN-US;}
@page WordSection1 {size:612.0pt 792.0pt; margin:72.0pt 72.0pt 72.0pt 72.0pt;}
div.WordSection1 {page:WordSection1;}
/* List Definitions */
@list l0 {mso-list-id:1059133871; mso-list-type:hybrid; mso-list-template-ids:-1131417510 67698689;}
@list l0:level1 {mso-level-number-format:bullet; mso-level-text:\\F0B7; mso-level-tab-stop:none; mso-level-number-position:left; text-indent:-18.0pt; font-family:Symbol;}
ol {margin-bottom:0cm;} ul {margin-bottom:0cm;}
--></style>"""


def outlook(body, sheet=""):
    return f"""<html xmlns:v="urn:schemas-microsoft-com:vml" xmlns:o="urn:schemas-microsoft-com:office:office" xmlns:w="urn:schemas-microsoft-com:office:word" xmlns:m="http://schemas.microsoft.com/office/2004/12/omml" xmlns="http://www.w3.org/TR/REC-html40"><head><meta http-equiv=Content-Type content="text/html; charset=utf-8"><meta name=Generator content="Microsoft Word 15 (filtered medium)"><!--[if !mso]><style>v\\:* {{behavior:url(#default#VML);}}
o\\:* {{behavior:url(#default#VML);}}
w\\:* {{behavior:url(#default#VML);}}
.shape {{behavior:url(#default#VML);}}
</style><![endif]--><style>{WORD_SHEET}{sheet}<!--[if gte mso 9]><xml>
<o:shapedefaults v:ext="edit" spidmax="1026" />
</xml><![endif]--><!--[if gte mso 9]><xml>
<o:shapelayout v:ext="edit">
<o:idmap v:ext="edit" data="1" />
</o:shapelayout></xml><![endif]--></head><body lang=EN-GB link="#0563C1" vlink="#954F72" style='word-wrap:break-word'><div class=WordSection1>{body}</div></body></html>"""


def ms_p(t, more=""): return f"<p class=MsoNormal{more}>{t}<o:p></o:p></p>"
MS_NIL = "<p class=MsoNormal><o:p>&nbsp;</o:p></p>"
def ms_li(t, level=1): return f"<p class=MsoListParagraph style='margin-left:{36 * level}.0pt;text-indent:-18.0pt;mso-list:l0 level{level} lfo1'><![if !supportLists]><span style='font-family:Symbol'><span style='mso-list:Ignore'>·<span style='font:7.0pt \"Times New Roman\"'>&nbsp;&nbsp;&nbsp;&nbsp;&nbsp;&nbsp;&nbsp;&nbsp; </span></span></span><![endif]>{t}<o:p></o:p></p>"
def ms_head(frm, sent, to, subj): return f"<div><div style='border:none;border-top:solid #E1E1E1 1.0pt;padding:3.0pt 0cm 0cm 0cm'><p class=MsoNormal><b><span lang=EN-US style='mso-fareast-language:EN-GB'>From:</span></b><span lang=EN-US style='mso-fareast-language:EN-GB'> {frm} <br><b>Sent:</b> {sent}<br><b>To:</b> {to}<br><b>Subject:</b> {subj}<o:p></o:p></span></p></div></div>"
