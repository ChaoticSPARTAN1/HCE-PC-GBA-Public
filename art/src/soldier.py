"""Neutral color-key fixture. Production player art requires an owned-source bake."""
from pix import Canvas, TEAM_LIGHT, TEAM_MID, TEAM_DARK, OUTLINE


def build():
    sheet=Canvas(192,160)
    for row in range(5):
        for facing in range(8):
            x,y=facing*24,row*32
            if row==4:
                sheet.rect(x+3,y+25,18,4,OUTLINE)
                sheet.rect(x+9,y+24,9,4,TEAM_MID)
                continue
            sheet.rect(x+9,y+3,6,6,(122,130,138))
            sheet.rect(x+7,y+10,10,11,TEAM_MID)
            sheet.rect(x+7,y+10,3,11,TEAM_LIGHT)
            sheet.rect(x+14,y+10,3,11,TEAM_DARK)
            sheet.rect(x+4,y+11,3,10,(69,78,88))
            sheet.rect(x+17,y+11,3,10,(69,78,88))
            stride=2 if row==1 else -2 if row==2 else 0
            sheet.rect(x+8+stride,y+21,3,9,(69,78,88))
            sheet.rect(x+13-stride,y+21,3,9,(69,78,88))
    return sheet


if __name__=='__main__':
    image=build();print(image.save('sprites/soldier.png'),len(image.colours()),'colours')
